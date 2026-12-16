export module Game:Chat;

import Core;
import Core.Log;
import Entity;
import Network;
import UI;

// Multiplayer text chat model. Main thread only (NetworkManager contract).
export class ChatSystem final
{
public:

	static constexpr size_t c_maxMessages = 100;
	static constexpr size_t c_maxTextLength = ChatPanel::c_maxTextLength;
	// Event-filter cap; the Gq* filter in the Game layer repeats this number by hand.
	static constexpr size_t c_maxEventBytes = 256;

	static bool handlesEvent(oc::string_view name) { return name == "ChM"; }
	static bool allowsEvent(oc::string_view name, oc::span<const uint8> data)
	{
		return handlesEvent(name) && data.size() <= c_maxEventBytes;
	}

	void reset()
	{
		m_messages.clear();
		++m_generation;
	}

	void send(oc::string_view text)
	{
		if (text.empty())
			return;
		if (text.size() > c_maxTextLength)
			text = text.substr(0, c_maxTextLength);
		uint8 buffer[c_maxEventBytes];
		NetWriter writer(buffer);
		writer.writeString(text);
		if (writer.overflowed())
			return;
		Globals::networkManager.fireNetworkEvent("ChM", writer.data());
	}

	void handleNetEvent()
	{
		NetReader reader(Globals::networkManager.currentEventData());
		const oc::string_view text = reader.readString();
		if (reader.overflowed() || text.empty())
			return;
		Message message;
		message.clientId = Globals::networkManager.currentEventSender();
		message.text = oc::string(text.substr(0, c_maxTextLength));
		for (char& c : message.text)
			if ((unsigned char)c < 0x20)
				c = ' ';
		if (m_messages.size() >= c_maxMessages)
			m_messages.erase(m_messages.begin());
		m_messages.push_back(oc::move(message));
		++m_generation;
	}

	// Bumps on every log change - main pushes a fresh view only then (see main.cpp).
	uint32 generation() const { return m_generation; }

	ChatView view() const
	{
		ChatView v;
		const uint32 self = Globals::networkManager.localClientId();
		v.messages.reserve(m_messages.size());
		for (const Message& message : m_messages)
			v.messages.push_back({ message.clientId, message.clientId == self, message.text });
		return v;
	}

private:

	struct Message
	{
		uint32 clientId = 0;
		oc::string text;
	};

	oc::vector<Message> m_messages;
	uint32 m_generation = 1;
};
