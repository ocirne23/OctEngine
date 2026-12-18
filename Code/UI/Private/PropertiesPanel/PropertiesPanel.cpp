module;
// OcScriptField is included in the global module fragment: after `module UI;` it collides with the std header units.
#include "ScriptAPI.h"
#include "ImguiGmf.h"
module UI;

import Core;
import Core.imgui;
import Core.glm;
import Entity;
import RendererVK;
import Script;
import :PropertiesPanel;

void PropertiesPanel::render(Entity* selected)
{
	if (!selected)
	{
		ImGui::TextDisabled("No entity selected");
		return;
	}

	if (ImGui::CollapsingHeader("Entity", ImGuiTreeNodeFlags_DefaultOpen))
	{
		ImGui::AlignTextToFramePadding();
		ImGui::Text("Name");
		ImGui::SameLine(80.0f);
		ImGui::SetNextItemWidth(-1.0f);
		{
			char nameBuf[256];
			strncpy_s(nameBuf, sizeof(nameBuf), selected->getName(), sizeof(nameBuf) - 1);
			nameBuf[sizeof(nameBuf) - 1] = '\0';
			if (ImGui::InputText("##pp_name", nameBuf, sizeof(nameBuf), ImGuiInputTextFlags_EnterReturnsTrue))
				selected->setName(nameBuf);
		}

		{
			const oc::string& sourceFile = selected->getSourceFile();
			ImGui::AlignTextToFramePadding();
			ImGui::Text("Asset");
			ImGui::SameLine(80.0f);
			ImGui::SetNextItemWidth(-1.0f);
			ImGui::TextWrapped("%s", sourceFile.empty() ? "<inline>" : sourceFile.c_str());
		}

		{
			ImGui::AlignTextToFramePadding();
			ImGui::Text("Enabled");
			ImGui::SameLine(80.0f);
			bool enabled = selected->isEnabled();
			if (ImGui::Checkbox("##pp_enabled", &enabled)) // queued: setEnabled walks physics bodies on main
				m_changes.push_back({ EntityChange::SetEnabled{ EntityPtr(selected), enabled } });
		}
	}

	if (ImGui::CollapsingHeader("Transform", ImGuiTreeNodeFlags_DefaultOpen))
	{
		ImGui::AlignTextToFramePadding();
		ImGui::Text("Position");
		ImGui::SameLine(80.0f);
		ImGui::SetNextItemWidth(-1.0f);
		ImGui::DragFloat3("##pp_pos", &selected->pos.x, 0.05f);

		ImGui::AlignTextToFramePadding();
		ImGui::Text("Scale");
		ImGui::SameLine(80.0f);
		ImGui::SetNextItemWidth(-1.0f);
		ImGui::DragFloat("##pp_scale", &selected->scale, 0.01f, 0.0001f, 10000.0f);

		glm::vec3 euler = glm::degrees(glm::eulerAngles(selected->rot));
		ImGui::AlignTextToFramePadding();
		ImGui::Text("Rotation");
		ImGui::SameLine(80.0f);
		ImGui::SetNextItemWidth(-1.0f);
		if (ImGui::DragFloat3("##pp_rot", &euler.x, 0.5f))
			selected->rot = glm::quat(glm::radians(euler));
	}

	if (RenderComponent* rc = getComponent<RenderComponent>(selected))
	{
		if (ImGui::CollapsingHeader("Render", ImGuiTreeNodeFlags_DefaultOpen))
		{
			const RenderComponent::SpawnInfo* info = getRenderSpawnInfo(selected);

			ImGui::AlignTextToFramePadding();
			ImGui::Text("Container");
			ImGui::SameLine(100.0f);
			ImGui::SetNextItemWidth(-1.0f);
			ImGui::TextWrapped("%s", (info && info->container) ? info->container->getFilePath().c_str() : "<none>");
			if (info && info->bake)
				ImGui::Text("Static bake: %u pieces in one mesh", info->bake->pieces);

			ImGui::AlignTextToFramePadding();
			ImGui::Text("Node");
			ImGui::SameLine(100.0f);
			ImGui::TextWrapped("%s", info ? info->nodePath.c_str() : "<none>");

			if (info)
			{
				ImGui::AlignTextToFramePadding();
				ImGui::Text("Position");
				ImGui::SameLine(100.0f);
				ImGui::Text("%.3f, %.3f, %.3f", info->localTransform.pos.x, info->localTransform.pos.y, info->localTransform.pos.z);

				ImGui::AlignTextToFramePadding();
				ImGui::Text("Scale");
				ImGui::SameLine(100.0f);
				ImGui::Text("%.3f", info->localTransform.scale);

				glm::vec3 euler = glm::degrees(glm::eulerAngles(info->localTransform.quat));
				ImGui::AlignTextToFramePadding();
				ImGui::Text("Rotation");
				ImGui::SameLine(100.0f);
				ImGui::Text("%.2f, %.2f, %.2f", euler.x, euler.y, euler.z);
			}

			ImGui::AlignTextToFramePadding();
			ImGui::Text("Mesh insts");
			ImGui::SameLine(100.0f);
			ImGui::Text("%zu", rc->node.getNumMeshInstances());
		}
	}

	if (ScriptComponent* script = getComponent<ScriptComponent>(selected))
	{
		if (ImGui::CollapsingHeader("Script", ImGuiTreeNodeFlags_DefaultOpen))
		{
			ImGui::AlignTextToFramePadding();
			ImGui::Text("Script");
			ImGui::Text("Enabled");
			ImGui::SameLine(80.0f);
			ImGui::Checkbox("##pp_script_enabled", &script->enabled);
			drawScriptDataFields(*script);
		}
	}
}

// The exposed ScriptData fields, edited LIVE in the running instance. NOT serialized: the .pre keeps the initial value.
// The layout comes from the loaded module's field table.
void PropertiesPanel::drawScriptDataFields(ScriptComponent& script)
{
	const ScriptModule* module = script.scriptModule;
	if (module == nullptr || module->dataFields == nullptr || module->numDataFields <= 0)
		return;
	// After a hot-reload that changed the fields, this table is stale until the next entry point reallocates the block.
	if (script.scriptData == nullptr || script.scriptDataLayoutId != module->dataLayoutId)
		return;

	// The table is void* in ScriptModule: cast it once here.
	const OcScriptField* fields = static_cast<const OcScriptField*>(module->dataFields);

	ImGui::SeparatorText("Script Data");
	for (int i = 0; i < module->numDataFields; ++i)
	{
		const OcScriptField& field = fields[i];
		if (field.offset < 0 || static_cast<uint32>(field.offset) >= script.scriptDataSize)
			continue;
		void* value = script.scriptData.get() + field.offset;

		ImGui::PushID(i);
		ImGui::AlignTextToFramePadding();
		ImGui::Text("%s", field.name);
		ImGui::SameLine(120.0f);
		ImGui::SetNextItemWidth(-1.0f);
		switch (field.type)
		{
		case OC_FIELD_INT:   ImGui::DragInt("##v", static_cast<int*>(value)); break;
		case OC_FIELD_FLOAT: ImGui::DragFloat("##v", static_cast<float*>(value), 0.01f); break;
		case OC_FIELD_BOOL:  ImGui::Checkbox("##v", static_cast<bool*>(value)); break;
		case OC_FIELD_VEC2:  ImGui::DragFloat2("##v", static_cast<float*>(value), 0.01f); break;
		case OC_FIELD_VEC3:  ImGui::DragFloat3("##v", static_cast<float*>(value), 0.01f); break;
		case OC_FIELD_VEC4:  ImGui::DragFloat4("##v", static_cast<float*>(value), 0.01f); break;
		case OC_FIELD_QUAT:  ImGui::DragFloat4("##v", &static_cast<glm::quat*>(value)->x, 0.01f); break;
		case OC_FIELD_STRING:
		{
			// Interned, not copied: commit on Enter, since the intern set never shrinks.
			const char* current = *static_cast<const char* const*>(value);
			char buffer[256];
			strncpy_s(buffer, sizeof(buffer), current != nullptr ? current : "", sizeof(buffer) - 1);
			if (ImGui::InputText("##v", buffer, sizeof(buffer), ImGuiInputTextFlags_EnterReturnsTrue))
				*static_cast<const char**>(value) = Globals::scriptContext.internString(buffer);
			break;
		}
		default: ImGui::TextDisabled("(unsupported)"); break;
		}
		ImGui::PopID();
	}
}
