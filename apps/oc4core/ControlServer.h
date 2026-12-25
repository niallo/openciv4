#pragma once

// Localhost NDJSON-RPC 2.0 control bridge for external tools and the oc4-mcp server.
//
// Runs a loopback-only TCP listener (127.0.0.1) on an I/O thread, authenticates clients with
// a per-session bearer token (written to My Games/openciv4/control.json), answers lightweight
// session.status queries immediately from cached state (even while TurnWorker runs AI turns),
// and queues all game/Python requests to be drained on the engine's main thread when the
// TurnWorker is idle.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace oc4::host
{
	class ControlServer
	{
	public:
		struct Status
		{
			std::string phase = "starting"; // starting | menu | human_turn | ai_turn | game_over
			std::string mode = "play";      // menu | play | headless | view
			std::string mod;
			std::string civ4;
			int turn = -1;
			std::string year;
			int activePlayer = -1;
			uint64_t versionSeq = 1;
			bool multiplayer = false;
			std::vector<std::string> waitingOn;

			std::string stateVersion() const;
		};

		ControlServer() = default;
		~ControlServer();
		ControlServer(const ControlServer&) = delete;
		ControlServer& operator=(const ControlServer&) = delete;

		// Starts listening on 127.0.0.1:port (0 = ephemeral). If token is empty, generates a
		// random 32-hex-char token. Writes discoveryPath atomically when non-empty.
		bool start(uint16_t port, std::string token, const std::filesystem::path& discoveryPath,
			const std::string& modFolder, const std::string& civ4Root, const std::string& mode);

		// Stops accepting, closes clients, joins threads, and removes discoveryPath if owned by this PID.
		void stop();

		bool active() const { return m_running.load(); }
		uint16_t port() const { return m_port.load(); }
		const std::string& token() const { return m_token; }
		const std::filesystem::path& discoveryPath() const { return m_discoveryPath; }

		// Updates cached status (safe from main thread) and optionally bumps versionSeq.
		void updateStatus(const Status& status);
		uint64_t bumpVersion();
		Status status() const;

		// Drains queued main-thread requests up to budgetMs (always at least 1 if queue non-empty).
		// Returns number of requests processed.
		size_t drain(const std::function<std::string(const std::string&)>& handler, int budgetMs = 8);

		// Broadcasts an async JSON event line to all authenticated clients.
		void notify(const std::string& eventName, const std::string& paramsJson);

		// Helper for JSON string escaping.
		static std::string jsonEscape(const std::string& s);

	private:
		struct Client;
		struct PendingRequest
		{
			uint64_t clientId = 0;
			std::string rawLine;
		};

		void acceptLoop();
		void clientLoop(std::shared_ptr<Client> client);
		void sendToClient(uint64_t clientId, const std::string& line);
		std::string formatStatusJson() const;
		void writeDiscoveryFile();
		void removeDiscoveryFile();

		std::atomic<bool> m_running = false;
		std::atomic<uint16_t> m_port = 0;
		uintptr_t m_listener = ~uintptr_t(0);
		std::string m_token;
		std::filesystem::path m_discoveryPath;
		uint64_t m_pid = 0;
		std::atomic<uint64_t> m_nextClientId = 1;

		std::thread m_acceptThread;
		mutable std::mutex m_clientsMutex;
		std::vector<std::shared_ptr<Client>> m_clients;

		mutable std::mutex m_statusMutex;
		Status m_status;

		std::mutex m_queueMutex;
		std::deque<PendingRequest> m_queue;
	};
}
