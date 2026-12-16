export module UI:PropertiesPanel;

import Core;
import Entity;

export class PropertiesPanel
{
public:
	void render(Entity* selected);
	// Appends into the frame's merged drain (UI::takeEntityChanges); clear() keeps this panel's capacity.
	void takeChanges(oc::vector<EntityChange>& out)
	{
		if (m_changes.empty())
			return;
		out.insert(out.end(), oc::make_move_iterator(m_changes.begin()), oc::make_move_iterator(m_changes.end()));
		m_changes.clear();
	}

private:
	oc::vector<EntityChange> m_changes; // enable-toggles: main-thread work, drained via UI::takeEntityChanges

	// Exposed ScriptData fields, edited live (see the .cpp).
	void drawScriptDataFields(ScriptComponent& script);
};
