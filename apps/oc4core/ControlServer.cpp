#include "ControlServer.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>

namespace oc4::host
{
	namespace
	{
		constexpr size_t kMaxLineBytes = 4u << 20; // 4 MiB

		void initSockets()
		{
			static const bool ok = [] {
				WSADATA data{};
				return WSAStartup(MAKEWORD(2, 2), &data) == 0;
			}();
			(void)ok;
		}

		uint64_t currentPid()
		{
#ifdef _WIN32
			return static_cast<uint64_t>(GetCurrentProcessId());
#else
			return static_cast<uint64_t>(getpid());
#endif
		}

		std::string generateToken()
		{
			std::random_device rd;
			static constexpr char kHex[] = "0123456789abcdef";
			std::string out;
			out.reserve(32);
			for (int i = 0; i < 4; ++i)
			{
				const uint32_t v = rd();
				for (int j = 0; j < 8; ++j)
					out.push_back(kHex[(v >> (j * 4)) & 0xF]);
			}
			return out;
		}

		bool sendAll(SOCKET s, const char* data, size_t size)
		{
			while (size > 0)
			{
				const int n = ::send(s, data, int(std::min<size_t>(size, 1 << 20)), 0);
				if (n <= 0)
					return false;
				data += n;
				size -= size_t(n);
			}
			return true;
		}

		// Minimal JSON helpers for I/O-thread auth + session.status fast path (everything else
		// goes through embedded Python's json module on the main thread).
		void skipWs(const std::string& s, size_t& i)
		{
			while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n'))
				++i;
		}

		bool parseJsonString(const std::string& s, size_t& i, std::string& out)
		{
			skipWs(s, i);
			if (i >= s.size() || s[i] != '"')
				return false;
			++i;
			out.clear();
			while (i < s.size())
			{
				const char c = s[i++];
				if (c == '"')
					return true;
				if (c == '\\')
				{
					if (i >= s.size())
						return false;
					const char e = s[i++];
					switch (e)
					{
					case '"': out.push_back('"'); break;
					case '\\': out.push_back('\\'); break;
					case '/': out.push_back('/'); break;
					case 'b': out.push_back('\b'); break;
					case 'f': out.push_back('\f'); break;
					case 'n': out.push_back('\n'); break;
					case 'r': out.push_back('\r'); break;
					case 't': out.push_back('\t'); break;
					default: out.push_back(e); break;
					}
				}
				else
					out.push_back(c);
			}
			return false;
		}

		bool skipJsonValue(const std::string& s, size_t& i, size_t& start, size_t& end)
		{
			skipWs(s, i);
			if (i >= s.size())
				return false;
			start = i;
			const char c = s[i];
			if (c == '"')
			{
				std::string tmp;
				if (!parseJsonString(s, i, tmp))
					return false;
				end = i;
				return true;
			}
			if (c == '{' || c == '[')
			{
				const char open = c, close = (c == '{') ? '}' : ']';
				int depth = 0;
				while (i < s.size())
				{
					if (s[i] == '"')
					{
						std::string tmp;
						if (!parseJsonString(s, i, tmp))
							return false;
						continue;
					}
					if (s[i] == open)
						++depth;
					else if (s[i] == close && --depth == 0)
					{
						++i;
						end = i;
						return true;
					}
					++i;
				}
				return false;
			}
			while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']' && s[i] != ' ' && s[i] != '\t' && s[i] != '\r' && s[i] != '\n')
				++i;
			end = i;
			return end > start;
		}

		bool findTopLevelField(const std::string& obj, const char* targetKey, std::string& rawValue)
		{
			size_t i = 0;
			skipWs(obj, i);
			if (i >= obj.size() || obj[i] != '{')
				return false;
			++i;
			while (i < obj.size())
			{
				skipWs(obj, i);
				if (i >= obj.size() || obj[i] == '}')
					return false;
				std::string key;
				if (!parseJsonString(obj, i, key))
					return false;
				skipWs(obj, i);
				if (i >= obj.size() || obj[i] != ':')
					return false;
				++i;
				size_t vs = 0, ve = 0;
				if (!skipJsonValue(obj, i, vs, ve))
					return false;
				if (key == targetKey)
				{
					rawValue = obj.substr(vs, ve - vs);
					return true;
				}
				skipWs(obj, i);
				if (i < obj.size() && obj[i] == ',')
					++i;
			}
			return false;
		}

		bool unquote(const std::string& raw, std::string& out)
		{
			size_t i = 0;
			return parseJsonString(raw, i, out);
		}
	}

	struct ControlServer::Client
	{
		uint64_t id = 0;
		SOCKET socket = INVALID_SOCKET;
		std::atomic<bool> alive = true;
		std::atomic<bool> authed = false;
		std::mutex sendMutex;
		std::thread reader;

		bool sendLine(const std::string& line)
		{
			std::lock_guard lock(sendMutex);
			if (!alive.load() || socket == INVALID_SOCKET)
				return false;
			if (!sendAll(socket, line.data(), line.size()))
				return false;
			if (line.empty() || line.back() != '\n')
				return sendAll(socket, "\n", 1);
			return true;
		}

		void closeSocket()
		{
			alive = false;
			std::lock_guard lock(sendMutex);
			if (socket != INVALID_SOCKET)
			{
				::shutdown(socket, SD_BOTH);
				closesocket(socket);
				socket = INVALID_SOCKET;
			}
		}
	};

	std::string ControlServer::Status::stateVersion() const
	{
		if (turn < 0)
			return "menu.v" + std::to_string(versionSeq);
		return "t" + std::to_string(turn) + ".v" + std::to_string(versionSeq);
	}

	std::string ControlServer::jsonEscape(const std::string& s)
	{
		std::string out;
		out.reserve(s.size() + 8);
		for (unsigned char c : s)
		{
			switch (c)
			{
			case '"': out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\b': out += "\\b"; break;
			case '\f': out += "\\f"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				if (c < 0x20)
				{
					char buf[8];
					std::snprintf(buf, sizeof(buf), "\\u%04x", unsigned(c));
					out += buf;
				}
				else
					out.push_back(char(c));
				break;
			}
		}
		return out;
	}

	ControlServer::~ControlServer() { stop(); }

	bool ControlServer::start(uint16_t port, std::string token, const std::filesystem::path& discoveryPath,
		const std::string& modFolder, const std::string& civ4Root, const std::string& mode)
	{
		if (m_running.load())
			return true;
		initSockets();

		const SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
		if (s == INVALID_SOCKET)
			return false;

		const int one = 1;
		::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof(one));

		sockaddr_in addr{};
		addr.sin_family = AF_INET;
		addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		addr.sin_port = htons(port);

		if (::bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || ::listen(s, 16) != 0)
		{
			closesocket(s);
			return false;
		}

		socklen_t len = sizeof(addr);
		if (::getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len) == 0)
			m_port = ntohs(addr.sin_port);
		else
			m_port = port;

		m_listener = uintptr_t(s);
		m_token = token.empty() ? generateToken() : std::move(token);
		m_discoveryPath = discoveryPath;
		m_pid = currentPid();

		{
			std::lock_guard lock(m_statusMutex);
			m_status.mod = modFolder;
			m_status.civ4 = civ4Root;
			m_status.mode = mode;
			m_status.phase = (mode == "menu") ? "menu" : "starting";
		}

		m_running = true;
		writeDiscoveryFile();
		m_acceptThread = std::thread(&ControlServer::acceptLoop, this);
		return true;
	}

	void ControlServer::stop()
	{
		if (!m_running.exchange(false))
			return;

		if (m_listener != ~uintptr_t(0))
		{
			const SOCKET s = static_cast<SOCKET>(m_listener);
			m_listener = ~uintptr_t(0);
			::shutdown(s, SD_BOTH);
			closesocket(s);
		}

		if (m_acceptThread.joinable())
			m_acceptThread.join();

		std::vector<std::shared_ptr<Client>> clients;
		{
			std::lock_guard lock(m_clientsMutex);
			clients.swap(m_clients);
		}
		for (auto& c : clients)
			c->closeSocket();
		for (auto& c : clients)
			if (c->reader.joinable())
				c->reader.join();

		{
			std::lock_guard lock(m_queueMutex);
			m_queue.clear();
		}

		removeDiscoveryFile();
	}

	void ControlServer::updateStatus(const Status& s)
	{
		std::lock_guard lock(m_statusMutex);
		const uint64_t prevSeq = m_status.versionSeq;
		m_status = s;
		if (m_status.versionSeq < prevSeq)
			m_status.versionSeq = prevSeq;
	}

	uint64_t ControlServer::bumpVersion()
	{
		std::lock_guard lock(m_statusMutex);
		return ++m_status.versionSeq;
	}

	ControlServer::Status ControlServer::status() const
	{
		std::lock_guard lock(m_statusMutex);
		return m_status;
	}

	std::string ControlServer::formatStatusJson() const
	{
		const Status st = status();
		std::ostringstream oss;
		oss << "{\"running\":true,\"pid\":" << m_pid
			<< ",\"port\":" << m_port.load()
			<< ",\"phase\":\"" << jsonEscape(st.phase) << "\""
			<< ",\"mode\":\"" << jsonEscape(st.mode) << "\""
			<< ",\"mod\":\"" << jsonEscape(st.mod) << "\""
			<< ",\"civ4\":\"" << jsonEscape(st.civ4) << "\""
			<< ",\"turn\":" << st.turn
			<< ",\"year\":\"" << jsonEscape(st.year) << "\""
			<< ",\"active_player\":" << st.activePlayer
			<< ",\"state_version\":\"" << jsonEscape(st.stateVersion()) << "\""
			<< ",\"multiplayer\":" << (st.multiplayer ? "true" : "false")
			<< ",\"waiting_on\":[";
		for (size_t i = 0; i < st.waitingOn.size(); ++i)
		{
			if (i > 0)
				oss << ',';
			oss << '"' << jsonEscape(st.waitingOn[i]) << '"';
		}
		oss << "]}";
		return oss.str();
	}

	void ControlServer::acceptLoop()
	{
		while (m_running.load())
		{
			const SOCKET listener = static_cast<SOCKET>(m_listener);
			if (listener == INVALID_SOCKET)
				break;
			sockaddr_in peer{};
			socklen_t peerLen = sizeof(peer);
			const SOCKET cs = ::accept(listener, reinterpret_cast<sockaddr*>(&peer), &peerLen);
			if (cs == INVALID_SOCKET)
			{
				if (!m_running.load())
					break;
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
				continue;
			}
			const int one = 1;
			::setsockopt(cs, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));

			auto client = std::make_shared<Client>();
			client->id = m_nextClientId++;
			client->socket = cs;
			{
				std::lock_guard lock(m_clientsMutex);
				// Prune closed clients opportunistically
				std::erase_if(m_clients, [](const std::shared_ptr<Client>& c) {
					if (!c->alive.load() && c->reader.joinable())
					{
						c->reader.join();
						return true;
					}
					return false;
				});
				m_clients.push_back(client);
			}
			client->reader = std::thread(&ControlServer::clientLoop, this, client);
		}
	}

	void ControlServer::clientLoop(std::shared_ptr<Client> client)
	{
		std::string buf;
		buf.reserve(4096);
		char chunk[4096];

		while (m_running.load() && client->alive.load())
		{
			const int n = ::recv(client->socket, chunk, int(sizeof(chunk)), 0);
			if (n <= 0)
				break;
			buf.append(chunk, size_t(n));
			if (buf.size() > kMaxLineBytes)
			{
				client->sendLine("{\"id\":null,\"error\":{\"code\":\"TOO_LARGE\",\"message\":\"request exceeds 4 MiB\"}}");
				break;
			}
			for (;;)
			{
				const size_t nl = buf.find('\n');
				if (nl == std::string::npos)
					break;
				std::string line = buf.substr(0, nl);
				if (!line.empty() && line.back() == '\r')
					line.pop_back();
				buf.erase(0, nl + 1);
				if (line.empty())
					continue;

				std::string idRaw = "null";
				findTopLevelField(line, "id", idRaw);

				std::string methodRaw, method;
				if (!findTopLevelField(line, "method", methodRaw) || !unquote(methodRaw, method))
				{
					client->sendLine("{\"id\":" + idRaw + ",\"error\":{\"code\":\"BAD_REQUEST\",\"message\":\"missing method\"}}");
					continue;
				}

				if (method == "auth")
				{
					std::string paramsRaw, tokenRaw, tok;
					const bool ok = findTopLevelField(line, "params", paramsRaw) &&
						findTopLevelField(paramsRaw, "token", tokenRaw) &&
						unquote(tokenRaw, tok) && tok == m_token;
					if (!ok)
					{
						client->sendLine("{\"id\":" + idRaw + ",\"error\":{\"code\":\"UNAUTHORIZED\",\"message\":\"invalid auth token\"}}");
						client->alive = false;
						break;
					}
					client->authed = true;
					std::ostringstream oss;
					oss << "{\"id\":" << idRaw << ",\"result\":{\"ok\":true,\"protocol\":1,\"pid\":" << m_pid << ",\"port\":" << m_port.load() << "}}";
					client->sendLine(oss.str());
					continue;
				}

				if (!client->authed.load())
				{
					client->sendLine("{\"id\":" + idRaw + ",\"error\":{\"code\":\"UNAUTHORIZED\",\"message\":\"authenticate first with method 'auth'\"}}");
					continue;
				}

				if (method == "session.status")
				{
					client->sendLine("{\"id\":" + idRaw + ",\"result\":" + formatStatusJson() + "}");
					continue;
				}

				{
					std::lock_guard lock(m_queueMutex);
					m_queue.push_back(PendingRequest{ client->id, std::move(line) });
				}
			}
		}

		client->closeSocket();
	}

	void ControlServer::sendToClient(uint64_t clientId, const std::string& line)
	{
		std::shared_ptr<Client> target;
		{
			std::lock_guard lock(m_clientsMutex);
			for (const auto& c : m_clients)
				if (c->id == clientId)
				{
					target = c;
					break;
				}
		}
		if (target)
			target->sendLine(line);
	}

	size_t ControlServer::drain(const std::function<std::string(const std::string&)>& handler, int budgetMs)
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(budgetMs);
		size_t count = 0;
		for (;;)
		{
			PendingRequest req;
			{
				std::lock_guard lock(m_queueMutex);
				if (m_queue.empty())
					break;
				req = std::move(m_queue.front());
				m_queue.pop_front();
			}
			std::string reply;
			try
			{
				reply = handler(req.rawLine);
			}
			catch (const std::exception& e)
			{
				std::string idRaw = "null";
				findTopLevelField(req.rawLine, "id", idRaw);
				reply = "{\"id\":" + idRaw + ",\"error\":{\"code\":\"INTERNAL\",\"message\":\"" + jsonEscape(e.what()) + "\"}}";
			}
			if (!reply.empty())
				sendToClient(req.clientId, reply);
			++count;
			if (std::chrono::steady_clock::now() >= deadline)
				break;
		}
		return count;
	}

	void ControlServer::notify(const std::string& eventName, const std::string& paramsJson)
	{
		const std::string msg = "{\"event\":\"" + jsonEscape(eventName) + "\",\"params\":" + paramsJson + "}";
		std::vector<std::shared_ptr<Client>> targets;
		{
			std::lock_guard lock(m_clientsMutex);
			for (const auto& c : m_clients)
				if (c->alive.load() && c->authed.load())
					targets.push_back(c);
		}
		for (const auto& c : targets)
			c->sendLine(msg);
	}

	void ControlServer::writeDiscoveryFile()
	{
		if (m_discoveryPath.empty())
			return;
		try
		{
			std::error_code ec;
			std::filesystem::create_directories(m_discoveryPath.parent_path(), ec);
			const auto tmp = m_discoveryPath.parent_path() / (m_discoveryPath.filename().string() + ".tmp." + std::to_string(m_pid));
			{
				std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
				if (!out)
					return;
				const Status st = status();
				out << "{\"pid\":" << m_pid
					<< ",\"port\":" << m_port.load()
					<< ",\"token\":\"" << jsonEscape(m_token) << "\""
					<< ",\"mod\":\"" << jsonEscape(st.mod) << "\""
					<< ",\"civ4\":\"" << jsonEscape(st.civ4) << "\""
					<< ",\"mode\":\"" << jsonEscape(st.mode) << "\"}\n";
			}
#ifndef _WIN32
			::chmod(tmp.c_str(), 0600);
#endif
			std::filesystem::rename(tmp, m_discoveryPath, ec);
			if (ec)
			{
				std::filesystem::copy_file(tmp, m_discoveryPath, std::filesystem::copy_options::overwrite_existing, ec);
				std::filesystem::remove(tmp, ec);
			}
		}
		catch (...)
		{
		}
	}

	void ControlServer::removeDiscoveryFile()
	{
		if (m_discoveryPath.empty())
			return;
		try
		{
			std::ifstream in(m_discoveryPath, std::ios::binary);
			if (!in)
				return;
			std::ostringstream ss;
			ss << in.rdbuf();
			in.close();
			std::string pidRaw;
			if (findTopLevelField(ss.str(), "pid", pidRaw) && pidRaw == std::to_string(m_pid))
			{
				std::error_code ec;
				std::filesystem::remove(m_discoveryPath, ec);
			}
		}
		catch (...)
		{
		}
	}
}
