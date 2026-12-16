module;

#include "ImguiGmf.h"

module UI;

import Core;
import File;
import Core.imgui;
import Core.Log;
import Core.glm;
import Core.SDL;
import Entity;
import RendererVK;
import Threading;

import :AssetBrowser;
import :SceneView;
import :PropertiesPanel;
import :OutputLog;
import :TweakPanel;
import :ProfilerPanel;
import :MemoryPanel;
import :ScriptEditor;
import :GameHudOverlay;
import :MainMenu;

void UI::initialize()
{
    ProfileScope scope("UI::initialize", EProfileCategory::UI);
    ImGuiContext* context = ImGui::GetCurrentContext();
    assert(context != nullptr && "Imgui must be initialized by renderer first");
    (void)context;

    ImGui::GetStyle().Colors[ImGuiCol_DockingEmptyBg] = ImVec4(0.0, 0.0, 0.0, 0.0);

    m_assetBrowser.initialize();
}

void UI::prepare()
{
    ProfileScope profileScope("UI prepare", EProfileCategory::UI);
    // Panel prepare() runs on workers and must never touch ImGui. updateJob() waits on the counter before NewFrame.
    if (m_profilerOpen)
        Globals::jobSystem.submit([this] { m_profilerPanel.prepare(); }, { "uiProfilerPrepare", EProfileCategory::UI }, EJobPriority::High, &m_prepareCounter);
    if (m_memoryOpen)
        Globals::jobSystem.submit([this] { m_memoryPanel.prepare(); }, { "uiMemoryPrepare", EProfileCategory::UI }, EJobPriority::High, &m_prepareCounter);
    if (m_logOpen)
        Globals::jobSystem.submit([this] { m_outputLog.prepare(); }, { "uiLogPrepare", EProfileCategory::UI }, EJobPriority::High, &m_prepareCounter);
    if (m_contentOpen)
        Globals::jobSystem.submit([this] { m_assetBrowser.prepare(); }, { "uiContentPrepare", EProfileCategory::UI }, EJobPriority::High, &m_prepareCounter);
}

void UI::update(const oc::vector<EntityPtr>& rootEntities, const Camera& camera, double deltaSec)
{
    {
        // Main thread only: the SDL3 backend touches the window (cursor, mouse capture).
        ProfileScope scope("ImGui backend new frame", EProfileCategory::UI);
        ImGui_ImplSDL3_NewFrame();
    }
    // rootEntities and camera are held by reference: they must outlive the post-update join.
    Globals::jobSystem.submitPostUpdate([this, &rootEntities, &camera, deltaSec] { updateJob(rootEntities, camera, deltaSec); },
        { "UI update", EProfileCategory::UI }, EJobPriority::Normal,
        EJobFlag_ForeignWait);
}

void UI::flushMainThreadWork()
{
    m_tweakPanel.flushDeferredCallbacks();
    m_entityEditor.flushMainThreadWork();
    m_animationEditor.flushMainThreadWork();
}

void UI::updateJob(const oc::vector<EntityPtr>& rootEntities, const Camera& camera, double deltaSec)
{
    {
        ProfileScope waitScope("UI prepare wait", EProfileCategory::Wait);
        Globals::jobSystem.wait(m_prepareCounter);
    }
    {
        ProfileScope scope("ImGui new frame", EProfileCategory::UI);
        ImGui::NewFrame();
    }

    if (m_mainMenu.isActive())
    {
        ProfileScope menuScope("Main menu", EProfileCategory::UI);
        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        m_viewportRect = Rect(glm::ivec2((int)viewport->Pos.x, (int)viewport->Pos.y),
            glm::ivec2(int(viewport->Pos.x + viewport->Size.x), int(viewport->Pos.y + viewport->Size.y)));
        m_isViewportGrabbed = false;
        m_isViewportFocused = false;
        m_hasViewportGainedFocus = false;
        m_mainMenu.render(m_viewportRect, m_tweakPanel.deferredCallbacks());
        m_mainMenu.renderPausedBox();
        if (m_mainMenu.isEscapeOpen())
            m_mainMenu.renderEscape(MainMenu::EEscapeLayout::Lobby);
        renderImGuiToSnapshot();
        return;
    }

    if (m_gameLayout)
    {
        ProfileScope layoutScope("Game layout", EProfileCategory::UI);
        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        m_logOpen = false;
        m_contentOpen = false;
        m_scriptEditorOpen = false;
        m_profilerOpen = false;
        m_memoryOpen = false;
        float viewportLeft = viewport->Pos.x;

        if (m_mainMenu.debugPanelsEnabled())
        {
            ProfileScope scope("Panel: Debug", EProfileCategory::UI);
            ImGui::SetNextWindowPos(viewport->Pos, ImGuiCond_Always);
            ImGui::SetNextWindowSizeConstraints(ImVec2(300.0f, viewport->Size.y), ImVec2(viewport->Size.x * 0.6f, viewport->Size.y));
            ImGui::SetNextWindowSize(ImVec2(460.0f, viewport->Size.y), ImGuiCond_FirstUseEver);
            const ImGuiWindowFlags debugFlags = ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar
                | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBringToFrontOnFocus;
            if (ImGui::Begin("##GameDebug", nullptr, debugFlags))
            {
                if (ImGui::BeginTabBar("##GameDebugTabs"))
                {
                    if (ImGui::BeginTabItem("Tweaks"))
                    {
                        ProfileScope tabScope("Panel: Tweaks", EProfileCategory::UI);
                        m_tweakPanel.render();
                        ImGui::EndTabItem();
                    }
                    if (ImGui::BeginTabItem("Profiler"))
                    {
                        ProfileScope tabScope("Panel: Profiler", EProfileCategory::UI);
                        m_profilerOpen = true;
                        m_profilerPanel.render();
                        ImGui::EndTabItem();
                    }
                    if (ImGui::BeginTabItem("Memory"))
                    {
                        ProfileScope tabScope("Panel: Memory", EProfileCategory::UI);
                        m_memoryOpen = true;
                        m_memoryPanel.render();
                        ImGui::EndTabItem();
                    }
                    if (ImGui::BeginTabItem("Log"))
                    {
                        ProfileScope tabScope("Panel: Log", EProfileCategory::UI);
                        m_logOpen = true;
                        m_outputLog.render();
                        ImGui::EndTabItem();
                    }
                    ImGui::EndTabBar();
                }
            }
            viewportLeft = ImGui::GetWindowPos().x + ImGui::GetWindowSize().x;
            ImGui::End();
        }

        renderFullscreenViewport(viewportLeft);

        {
            ProfileScope scope("Game chat", EProfileCategory::UI);
            m_chat.renderOverlay(m_viewportRect, "##GameViewport");
        }

        if (m_gizmo)
        {
            ProfileScope scope("Gizmo update", EProfileCategory::UI);
            m_gizmo->update(camera, m_viewportRect, nullptr, deltaSec);
        }

        m_mainMenu.renderPausedBox();
        if (m_mainMenu.isEscapeOpen())
        {
            ProfileScope scope("Escape menu", EProfileCategory::UI);
            m_mainMenu.renderEscape(MainMenu::EEscapeLayout::Game);
        }
        renderImGuiToSnapshot();
        return;
    }

    const bool editorPanels = m_mainMenu.editorPanelsEnabled();
    {
        ProfileScope scope("Dockspace", EProfileCategory::UI);
        ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->Pos);
        ImGui::SetNextWindowSize(viewport->Size);
        ImGui::SetNextWindowViewport(viewport->ID);

        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));

        const ImGuiWindowFlags rootWindowFlags = ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
            | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoInputs;
        ImGui::Begin("Root", nullptr, rootWindowFlags);
        ImGui::PopStyleVar(3);

        // KeepAliveOnly while hidden: unsubmitted docked windows would be undocked.
        ImGuiID dockspace_id = ImGui::GetID("Root");
        ImGui::DockSpace(dockspace_id, ImVec2(0.0f, 0.0f), editorPanels ? 0 : ImGuiDockNodeFlags_KeepAliveOnly);

        static bool first_time = true;
        if (first_time)
        {
            first_time = false;

            ImGui::DockBuilderRemoveNode(dockspace_id);
            ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
            ImGui::DockBuilderSetNodeSize(dockspace_id, viewport->Size);

            ImGuiID dock_id_top, dock_bottom;
            ImGuiID dock_id_left_bottom, dock_id_right_bottom;

            ImGui::DockBuilderSplitNode(dockspace_id, ImGuiDir_Up, 0.8f, &dock_id_top, &dock_bottom);
            ImGui::DockBuilderSplitNode(dock_bottom,  ImGuiDir_Left, 0.7f, &dock_id_left_bottom, &dock_id_right_bottom);

            ImGui::DockBuilderDockWindow("Content",    dock_id_left_bottom);
            ImGui::DockBuilderDockWindow("Log",        dock_id_left_bottom);
            ImGui::DockBuilderDockWindow("Profiler",   dock_id_left_bottom);
            ImGui::DockBuilderDockWindow("Properties", dock_id_left_bottom);

            ImGui::DockBuilderDockWindow("Script Editor", dock_id_right_bottom);
            ImGui::DockBuilderDockWindow("Entity Editor", dock_id_right_bottom);
            ImGui::DockBuilderDockWindow("Animation Editor", dock_id_right_bottom);
            ImGui::DockBuilderDockWindow("Memory",        dock_id_right_bottom);
            ImGui::DockBuilderDockWindow("Scene",         dock_id_right_bottom);
            ImGui::DockBuilderDockWindow("Tweaks",        dock_id_right_bottom);

            ImGui::DockBuilderDockWindow("Viewport",      dock_id_top);
            ImGui::DockBuilderFinish(dockspace_id);
        }

        ImGui::End();
    }

    if (!editorPanels)
    {
        m_logOpen = false;
        m_contentOpen = false;
        m_scriptEditorOpen = false;
        m_profilerOpen = false;
        m_memoryOpen = false;
        renderFullscreenViewport(ImGui::GetMainViewport()->Pos.x);
        if (m_gizmo)
        {
            ProfileScope scope("Gizmo update", EProfileCategory::UI);
            m_gizmo->update(camera, m_viewportRect, nullptr, deltaSec);
        }
        m_mainMenu.renderPausedBox();
        if (m_mainMenu.isEscapeOpen())
        {
            ProfileScope scope("Escape menu", EProfileCategory::UI);
            m_mainMenu.renderEscape(MainMenu::EEscapeLayout::Editor);
        }
        renderImGuiToSnapshot();
        return;
    }

    {
        ProfileScope scope("Panel: Viewport", EProfileCategory::UI);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        const bool viewportOpen = ImGui::Begin("Viewport", nullptr, ImGuiWindowFlags_NoBackground);

        // Runs even when the tab is hidden, or m_isViewportFocused would stick at its last visible value.
        const ImGuiContext* ctx = ImGui::GetCurrentContext();
        const bool isViewportGrabbed = (ctx->MovingWindow == ctx->CurrentWindow);
        const bool wasViewportGrabbed = m_isViewportGrabbed && !isViewportGrabbed;
        m_isViewportGrabbed = isViewportGrabbed;
        const bool isViewportFocused = viewportOpen && ImGui::IsWindowFocused(ImGuiFocusedFlags_DockHierarchy) && !m_isViewportGrabbed && !wasViewportGrabbed;
        m_hasViewportGainedFocus = isViewportFocused && !m_isViewportFocused;
        m_isViewportFocused = isViewportFocused;

        if (viewportOpen)
        {
            const ImVec2 size = ImGui::GetContentRegionAvail();
            const ImVec2 viewportPos = ImGui::GetCursorScreenPos();
            m_viewportRect = Rect(glm::ivec2(viewportPos.x, viewportPos.y), glm::ivec2(viewportPos.x + size.x, viewportPos.y + size.y));

            const ImRect dropRect(viewportPos, ImVec2(viewportPos.x + size.x, viewportPos.y + size.y));
            if (ImGui::BeginDragDropTargetCustom(dropRect, ImGui::GetID("##viewport_drop")))
            {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSET_FILE"))
                {
                    const char* droppedPath = static_cast<const char*>(payload->Data);
                    const ImVec2 mouse = ImGui::GetMousePos();
                    m_viewportChanges.push_back({ EntityChange::CreateViewport{
                        glm::ivec2(int(mouse.x), int(mouse.y)), oc::string(droppedPath) } });
                }
                ImGui::EndDragDropTarget();
            }

            ProfileScope hudScope("Game HUD overlay", EProfileCategory::UI);
            m_gameHudOverlay.render(m_viewportRect);
        }

        ImGui::End();
        ImGui::PopStyleVar(1);
    }

    {
        ProfileScope scope("Panel: Content", EProfileCategory::UI);
        m_contentOpen = ImGui::Begin("Content");
        if (m_contentOpen)
            m_assetBrowser.render();
        ImGui::End();

        // Only .dsl files open in the Script Editor.
        if (oc::string openPath = m_assetBrowser.takeScriptOpenRequest(); !openPath.empty())
        {
            m_scriptEditor.requestOpen(openPath);
            ImGui::SetWindowFocus("Script Editor");
        }

        if (oc::string editPath = m_assetBrowser.takeEntityEditRequest(); !editPath.empty())
            m_entityEditor.requestOpen(editPath);

        if (oc::string clipPath = m_assetBrowser.takeAnimationEditRequest(); !clipPath.empty())
        {
            m_animationEditor.requestOpen(clipPath);
            ImGui::SetWindowFocus("Animation Editor");
        }
        if (oc::string importPath = m_assetBrowser.takeAnimationImportRequest(); !importPath.empty())
        {
            m_animationEditor.requestImport(importPath);
            ImGui::SetWindowFocus("Animation Editor");
        }
    }

    {
        ProfileScope scope("Panel: Log", EProfileCategory::UI);
        m_logOpen = ImGui::Begin("Log");
        if (m_logOpen)
            m_outputLog.render();
        ImGui::End();
    }

    {
        ProfileScope scope("Panel: Profiler", EProfileCategory::UI);
        m_profilerOpen = ImGui::Begin("Profiler");
        if (m_profilerOpen)
            m_profilerPanel.render();
        ImGui::End();
    }

    {
        ProfileScope scope("Panel: Properties", EProfileCategory::UI);
        if (ImGui::Begin("Properties"))
            m_propertiesPanel.render(m_sceneView.getSelected());
        ImGui::End();
    }

    {
        ProfileScope scope("Panel: Script Editor", EProfileCategory::UI);
        if (ImGui::Begin("Script Editor"))
        {
            m_scriptEditorOpen = true;
            m_scriptEditor.render();
        }
        else
            m_scriptEditorOpen = false;
        ImGui::End();
    }

    {
        ProfileScope scope("Panel: Entity Editor", EProfileCategory::UI);
        if (ImGui::Begin("Entity Editor"))
        {
            m_entityEditor.render(m_sceneView.getSelected(), m_viewportRect);

            if (ImGui::BeginDragDropTargetCustom(
                ImRect(ImGui::GetWindowPos(),
                    ImVec2(ImGui::GetWindowPos().x + ImGui::GetWindowSize().x,
                           ImGui::GetWindowPos().y + ImGui::GetWindowSize().y)),
                ImGui::GetID("##ee_drop")))
            {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSET_FILE"))
                    m_entityEditor.requestOpen(static_cast<const char*>(payload->Data));
                ImGui::EndDragDropTarget();
            }
        }
        ImGui::End();

        if (oc::string revealPath = m_entityEditor.takeRevealRequest(); !revealPath.empty())
            m_assetBrowser.selectFile(revealPath);
        if (oc::string scriptPath = m_entityEditor.takeScriptOpenRequest(); !scriptPath.empty())
        {
            m_scriptEditor.requestOpen(scriptPath);
            ImGui::SetWindowFocus("Script Editor");
        }
    }

    {
        ProfileScope scope("Panel: Animation Editor", EProfileCategory::UI);
        if (ImGui::Begin("Animation Editor", nullptr, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
        {
            m_animationEditor.render(deltaSec);

            // Browser drags of .clip, model and .anm files arrive as TEXT_FILE.
            if (ImGui::BeginDragDropTargetCustom(
                ImRect(ImGui::GetWindowPos(),
                    ImVec2(ImGui::GetWindowPos().x + ImGui::GetWindowSize().x,
                           ImGui::GetWindowPos().y + ImGui::GetWindowSize().y)),
                ImGui::GetID("##ae_drop")))
            {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("TEXT_FILE"))
                    m_animationEditor.requestOpen(static_cast<const char*>(payload->Data));
                ImGui::EndDragDropTarget();
            }
        }
        ImGui::End();

        if (oc::string revealPath = m_animationEditor.takeRevealRequest(); !revealPath.empty())
            m_assetBrowser.selectFile(revealPath);
    }

    {
        ProfileScope scope("Panel: Memory", EProfileCategory::UI);
        m_memoryOpen = ImGui::Begin("Memory");
        if (m_memoryOpen)
            m_memoryPanel.render();
        ImGui::End();
    }

    {
        ProfileScope scope("Panel: Scene", EProfileCategory::UI);
        if (ImGui::Begin("Scene"))
            m_sceneView.render(rootEntities);
        ImGui::End();
    }

    if (Entity* selected = m_sceneView.getSelected(); selected != m_scriptSelectionTracked)
    {
        m_scriptSelectionTracked = selected;
        if (selected)
            if (ScriptComponent* script = getComponent<ScriptComponent>(selected))
                if (script->scriptModule)
                {
                    const oc::string& path = script->scriptModule->scriptPath;
                    if (FileSystem::extension(path) == ".dsl")
                        m_scriptEditor.requestOpen(path);
                }
    }

    // Last of its dock: the last submitted window is in front (Tweaks is the startup tab).
    {
        ProfileScope scope("Panel: Tweaks", EProfileCategory::UI);
        if (ImGui::Begin("Tweaks"))
            m_tweakPanel.render();
        ImGui::End();
    }

    // Last: the gizmo follows this frame's viewport rect and selection.
    if (m_gizmo)
    {
        ProfileScope scope("Gizmo update", EProfileCategory::UI);
        m_gizmo->update(camera, m_viewportRect, m_sceneView.getSelected(), deltaSec);
    }

    m_mainMenu.renderPausedBox();
    if (m_mainMenu.isEscapeOpen())
    {
        ProfileScope scope("Escape menu", EProfileCategory::UI);
        m_mainMenu.renderEscape(MainMenu::EEscapeLayout::Editor);
    }

    renderImGuiToSnapshot();
}

// Undecorated viewport window from `left` to the main viewport's right edge. Used by the game layout and by the
// editor while its panels are hidden.
void UI::renderFullscreenViewport(float left)
{
    ProfileScope scope("Panel: Viewport", EProfileCategory::UI);
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImVec2 vpPos(left, viewport->Pos.y);
    const ImVec2 vpSize(viewport->Pos.x + viewport->Size.x - left, viewport->Size.y);
    ImGui::SetNextWindowPos(vpPos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(vpSize, ImGuiCond_Always);
    if (m_gameLayoutFocusPending)
    {
        m_gameLayoutFocusPending = false;
        ImGui::SetNextWindowFocus();
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const ImGuiWindowFlags vpFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize
        | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBringToFrontOnFocus
        | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollWithMouse;
    const bool viewportOpen = ImGui::Begin("##GameViewport", nullptr, vpFlags);
    m_isViewportGrabbed = false;
    const bool isViewportFocused = viewportOpen && ImGui::IsWindowFocused();
    m_hasViewportGainedFocus = isViewportFocused && !m_isViewportFocused;
    m_isViewportFocused = isViewportFocused;
    m_viewportRect = Rect(glm::ivec2((int)vpPos.x, (int)vpPos.y), glm::ivec2(int(vpPos.x + vpSize.x), int(vpPos.y + vpSize.y)));
    if (viewportOpen)
    {
        ProfileScope hudScope("Game HUD overlay", EProfileCategory::UI);
        m_gameHudOverlay.render(m_viewportRect);
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}

void UI::handleKeyEvent(SDL_Event evt)
{
    if (m_scriptEditorOpen)
        m_scriptEditor.handleKeyEvent(evt);
}

// ImGui::GetDrawData() dies at the next NewFrame, so the lists are cloned here. Double-buffered: the job for frame N
// writes slot N&1, which held only what present N-2 used.
namespace
{
struct ImGuiSnapshot
{
    ImDrawData data;
    oc::vector<ImDrawList*> lists;
};
ImGuiSnapshot g_imguiSnapshots[2];
uint32 g_imguiSnapshotFlip = 0;
} // namespace

void UI::renderImGuiToSnapshot()
{
    ProfileScope profileScope("UI render", EProfileCategory::UI);
    ImGui::Render();

    ImGuiSnapshot& snapshot = g_imguiSnapshots[g_imguiSnapshotFlip & 1];
    ++g_imguiSnapshotFlip;
    for (ImDrawList* list : snapshot.lists)
        IM_DELETE(list);
    snapshot.lists.clear();

    const ImDrawData* src = ImGui::GetDrawData();
    snapshot.data = *src;
    // Textures must not point at the live context list. Main uploads textures in Renderer::updateImGuiTextures().
    snapshot.data.Textures = nullptr;
    for (int i = 0; i < snapshot.data.CmdLists.Size; ++i)
    {
        ImDrawList* clone = src->CmdLists[i]->CloneOutput();
        snapshot.data.CmdLists[i] = clone;
        snapshot.lists.push_back(clone);
    }
    Globals::rendererVK.setImGuiDrawData(&snapshot.data);
}