export module Game:Lobby;

import Core;
import Core.Log;
import Core.glm;
import Entity;
import Network;
import UI;
import :Match;
import :Chat;

// Multiplayer pre-game lobby: server-authoritative over the NetworkManager "Lb*" events. Protocol and flow: Menu.md.
// Clients act only on the server's LbS / LbX (sender 0). Main thread only; holds no entity handles. The countdown
// runs on the real clock.
export class LobbySystem final
{
public:

	static constexpr float c_countdownSeconds = 3.0f;

	static bool handlesEvent(oc::string_view name) { return name.size() >= 2 && name[0] == 'L' && name[1] == 'b'; }

	// Enter the lobby once the network started (host) or the connect began (client). `local`: offline, Start launches at once.
	void enter(bool host, bool coop, bool local = false)
	{
		m_host = host;
		m_coop = coop;
		m_local = local;
		m_state = EState::Lobby;
		m_players.clear();
		m_haveState = false;
		m_numTeams = 2;
		m_pvpMap = EPvpMap::Lane;
		if (m_host)
		{
			m_players.push_back({ 0, false, 0 });
			if (m_local)
				return;
			// Lobby traffic and chat only, until GameMatch installs its own filter.
			Globals::networkManager.setEventFilter([](uint32, oc::string_view name, oc::span<const uint8> data, Entity*)
			{
				return (handlesEvent(name) && data.size() <= 8) || ChatSystem::allowsEvent(name, data);
			});
		}
	}

	// Command-line start (no lobby ran): records the running state for menu clients joining later.
	void markStarted(bool coop)
	{
		m_state = EState::Started;
		m_coop = coop;
		m_host = Globals::networkManager.role() == ENetRole::Server;
	}

	// Exit-to-menu: back to a blank, inactive lobby (the network session is torn down with it).
	void reset()
	{
		m_state = EState::Inactive;
		m_local = false;
		m_players.clear();
		m_haveState = false;
		m_serverStart = false;
		m_clientConstruct = false;
		m_clientStart = false;
		m_countdown = 0.0f;
	}

	bool active() const { return m_state == EState::Lobby || m_state == EState::Countdown; }
	bool coop() const { return m_coop; }
	// PvP team setup for the launching GameMatch. False: not a PvP lobby.
	bool teamSettings(uint8& numTeams, oc::vector<oc::pair<uint32, uint8>>& picks) const
	{
		if (m_coop || m_state == EState::Inactive)
			return false;
		numTeams = (uint8)m_numTeams;
		picks.clear();
		for (const Player& player : m_players)
			picks.push_back({ player.clientId, player.team });
		return true;
	}
	EPvpMap pvpMap() const { return m_pvpMap; }

	// TRUE once, server: the countdown hit zero.
	bool takeServerStart() { return take(m_serverStart); }
	// TRUE once, client: the first lobby state arrived. Main builds the GameMatch inside the event dispatch.
	bool takeClientConstruct() { return take(m_clientConstruct); }
	// TRUE once, client: the server declared the game running.
	bool takeClientStart() { return take(m_clientStart); }

	// Server roster minus itself: who needs a capsule + world replay when the match launches.
	oc::vector<uint32> connectedClientIds() const
	{
		oc::vector<uint32> ids;
		for (const Player& player : m_players)
			if (player.clientId != 0)
				ids.push_back(player.clientId);
		return ids;
	}

	// Server join/left hooks. The lobby hook runs FIRST, so a late joiner's start signal precedes the world replay.
	void onClientJoined(uint32 clientId)
	{
		if (m_state == EState::Inactive)
			return;
		if (m_state == EState::Started)
		{
			broadcastState(); // "game is running" for the newcomer; in-game clients shrug it off
			return;
		}
		bool known = false;
		for (const Player& player : m_players)
			known |= player.clientId == clientId;
		if (!known)
			m_players.push_back({ clientId, false, leastPopulatedTeam() });
		if (m_state == EState::Countdown)
			cancelCountdown(); // the newcomer is not ready
		broadcastState();
	}

	void onClientLeft(uint32 clientId)
	{
		if (m_state != EState::Lobby && m_state != EState::Countdown)
			return;
		for (size_t i = 0; i < m_players.size(); ++i)
			if (m_players[i].clientId == clientId)
			{
				m_players.erase(m_players.begin() + i);
				break;
			}
		broadcastState();
	}

	void handleNetEvent(oc::string_view name)
	{
		const uint32 sender = Globals::networkManager.currentEventSender();
		NetReader reader(Globals::networkManager.currentEventData());
		if (m_host)
		{
			// Our own broadcasts self-dispatch here (sender 0): skipped.
			if (sender == 0)
				return;
			if (name == "LbR" && (m_state == EState::Lobby || m_state == EState::Countdown))
			{
				const bool ready = reader.read<uint8>() != 0;
				if (!reader.overflowed())
					applyReady(sender, ready);
			}
			else if (name == "LbT" && (m_state == EState::Lobby || m_state == EState::Countdown))
			{
				const uint8 team = reader.read<uint8>();
				if (!reader.overflowed())
					applyTeam(sender, team);
			}
			else if (name == "LbG")
				tryStartCountdown();
			return;
		}
		if (sender != 0 || m_state == EState::Inactive)
			return;
		if (name == "LbS")
		{
			const uint8 flags = reader.read<uint8>();
			const float remaining = reader.read<float>();
			const uint8 numTeams = reader.read<uint8>();
			const uint8 pvpMap = reader.read<uint8>();
			const uint8 count = reader.read<uint8>();
			oc::vector<Player> players;
			for (uint8 i = 0; i < count && !reader.overflowed(); ++i)
			{
				Player player;
				player.clientId = reader.read<uint32>();
				player.ready = reader.read<uint8>() != 0;
				player.team = reader.read<uint8>();
				players.push_back(player);
			}
			if (reader.overflowed())
				return;
			m_players = oc::move(players);
			m_numTeams = glm::clamp((int)numTeams, 2, c_maxTeams);
			m_pvpMap = (EPvpMap)glm::min((int)pvpMap, (int)EPvpMap::Count - 1);
			if ((flags & 4) != 0)
				clientMarkStarted((flags & 1) != 0);
			else
			{
				m_coop = (flags & 1) != 0;
				if (!m_haveState)
				{
					m_haveState = true;
					m_clientConstruct = true; // the mode is known: build the local GameMatch
				}
				m_state = (flags & 2) != 0 ? EState::Countdown : EState::Lobby;
				m_countdown = remaining;
			}
		}
		else if (name == "LbX")
		{
			const uint8 coop = reader.read<uint8>();
			if (!reader.overflowed())
				clientMarkStarted(coop != 0);
		}
	}

	// Main thread, every frame while the menu runs. Clients tick only the displayed number.
	void update(float deltaSec)
	{
		if (m_state != EState::Countdown)
			return;
		m_countdown -= deltaSec;
		if (m_host && m_countdown <= 0.0f)
		{
			m_state = EState::Started;
			m_serverStart = true;
			Log::info("Lobby: countdown finished, launching");
			uint8 buffer[4];
			NetWriter writer(buffer);
			writer.write<uint8>(m_coop ? 1 : 0);
			Globals::networkManager.fireNetworkEvent("LbX", writer.data());
			broadcastState(); // the started flag, also the record replayed at late joins
		}
	}

	LobbyView view() const
	{
		LobbyView v;
		v.valid = m_host || m_haveState;
		v.hosting = m_host;
		v.local = m_local;
		v.coop = m_coop;
		v.countdownActive = m_state == EState::Countdown;
		v.countdownRemaining = oc::max(m_countdown, 0.0f);
		v.numTeams = m_coop ? 1 : m_numTeams;
		v.pvpMap = (int)m_pvpMap;
		for (int i = 0; i < (int)EPvpMap::Count; ++i)
			v.pvpMapNames.push_back(pvpMapName((EPvpMap)i));
		const uint32 self = Globals::networkManager.localClientId();
		bool allReady = !m_players.empty();
		for (const Player& player : m_players)
		{
			allReady &= player.ready;
			const bool isSelf = player.clientId == self;
			if (isSelf)
			{
				v.localReady = player.ready;
				v.localTeam = player.team;
			}
			v.players.push_back({ player.clientId, player.team, player.ready, isSelf });
		}
		v.allReady = allReady;
		return v;
	}

	// The lobby page's button presses (main thread, polled from the UI).
	void handleAction(const LobbyAction& action)
	{
		if (!active() || action.type == LobbyAction::EType::None)
			return;
		if (action.type == LobbyAction::EType::ToggleReady)
		{
			if (m_host)
				applyReady(0, !readyOf(0));
			else
			{
				uint8 buffer[2];
				NetWriter writer(buffer);
				writer.write<uint8>(readyOf(Globals::networkManager.localClientId()) ? 0 : 1);
				Globals::networkManager.fireNetworkEvent("LbR", writer.data());
			}
		}
		else if (action.type == LobbyAction::EType::Start)
		{
			if (m_local)
			{
				m_state = EState::Started;
				m_serverStart = true;
				Log::info("Lobby: local start");
			}
			else if (m_host)
				tryStartCountdown();
			else
				Globals::networkManager.fireNetworkEvent("LbG");
		}
		else if (action.type == LobbyAction::EType::SetTeam && !m_coop)
		{
			if (m_host)
				applyTeam(0, action.team);
			else
			{
				uint8 buffer[2];
				NetWriter writer(buffer);
				writer.write<uint8>(action.team);
				Globals::networkManager.fireNetworkEvent("LbT", writer.data());
			}
		}
		else if (action.type == LobbyAction::EType::SetNumTeams && m_host && !m_coop)
		{
			const int numTeams = glm::clamp(action.numTeams, 2, c_maxTeams);
			if (numTeams == m_numTeams)
				return;
			m_numTeams = numTeams;
			for (Player& player : m_players)
				if (player.team >= m_numTeams)
					player.team = leastPopulatedTeam();
			if (m_state == EState::Countdown)
				cancelCountdown();
			broadcastState();
		}
		else if (action.type == LobbyAction::EType::SetPvpMap && m_host && !m_coop)
		{
			const EPvpMap map = (EPvpMap)glm::clamp(action.pvpMap, 0, (int)EPvpMap::Count - 1);
			if (map == m_pvpMap)
				return;
			m_pvpMap = map;
			if (m_state == EState::Countdown)
				cancelCountdown();
			broadcastState();
		}
	}

private:

	enum class EState : uint8 { Inactive, Lobby, Countdown, Started };

	// PvP team-count ceiling (= GameMaxTeams).
	static constexpr int c_maxTeams = 8;

	struct Player
	{
		uint32 clientId = 0;
		bool ready = false;
		uint8 team = 0;
	};

	static bool take(bool& flag)
	{
		const bool value = flag;
		flag = false;
		return value;
	}

	bool readyOf(uint32 clientId) const
	{
		for (const Player& player : m_players)
			if (player.clientId == clientId)
				return player.ready;
		return false;
	}

	void clientMarkStarted(bool coop)
	{
		m_coop = coop;
		if (!m_haveState)
		{
			m_haveState = true;
			m_clientConstruct = true;
		}
		if (m_state != EState::Started)
		{
			m_state = EState::Started;
			m_clientStart = true;
		}
	}

	// PvP: the team with the fewest seated players (lowest index on a tie). Co-op: team 0.
	uint8 leastPopulatedTeam() const
	{
		if (m_coop)
			return 0;
		int counts[c_maxTeams] = {};
		for (const Player& player : m_players)
			if (player.team < m_numTeams)
				++counts[player.team];
		uint8 best = 0;
		for (int t = 1; t < m_numTeams; ++t)
			if (counts[t] < counts[best])
				best = (uint8)t;
		return best;
	}

	void applyTeam(uint32 clientId, uint8 team) // server
	{
		if (m_coop || team >= m_numTeams)
			return;
		for (Player& player : m_players)
			if (player.clientId == clientId)
			{
				if (player.team == team)
					return;
				player.team = team;
			}
		if (m_state == EState::Countdown)
			cancelCountdown();
		broadcastState();
	}

	void applyReady(uint32 clientId, bool ready) // server
	{
		for (Player& player : m_players)
			if (player.clientId == clientId)
			{
				if (player.ready == ready)
					return;
				player.ready = ready;
			}
		if (!ready && m_state == EState::Countdown)
			cancelCountdown();
		broadcastState();
	}

	void tryStartCountdown() // server; validates all-ready whoever asked
	{
		if (m_state != EState::Lobby || m_players.empty())
			return;
		for (const Player& player : m_players)
			if (!player.ready)
				return;
		m_state = EState::Countdown;
		m_countdown = c_countdownSeconds;
		Log::info("Lobby: countdown started");
		broadcastState();
	}

	void cancelCountdown() // server; the caller broadcasts
	{
		m_state = EState::Lobby;
		m_countdown = 0.0f;
		Log::info("Lobby: countdown cancelled");
	}

	void broadcastState() // server
	{
		if (!m_host || m_local)
			return;
		uint8 buffer[256];
		NetWriter writer(buffer);
		writer.write<uint8>(uint8((m_coop ? 1 : 0) | (m_state == EState::Countdown ? 2 : 0)
			| (m_state == EState::Started ? 4 : 0)));
		writer.write<float>(oc::max(m_countdown, 0.0f));
		writer.write<uint8>((uint8)m_numTeams);
		writer.write<uint8>((uint8)m_pvpMap);
		const uint8 count = (uint8)oc::min(m_players.size(), (size_t)32);
		writer.write<uint8>(count);
		for (uint8 i = 0; i < count; ++i)
		{
			writer.write<uint32>(m_players[i].clientId);
			writer.write<uint8>(m_players[i].ready ? 1 : 0);
			writer.write<uint8>(m_players[i].team);
		}
		Globals::networkManager.fireNetworkEvent("LbS", writer.data());
	}

	oc::vector<Player> m_players;
	EState m_state = EState::Inactive;
	bool m_host = false;
	bool m_local = false;
	bool m_coop = false;
	bool m_haveState = false;
	bool m_serverStart = false;
	bool m_clientConstruct = false;
	bool m_clientStart = false;
	float m_countdown = 0.0f;
	int m_numTeams = 2;
	EPvpMap m_pvpMap = EPvpMap::Lane;
};
