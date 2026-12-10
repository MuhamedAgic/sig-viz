#include "app.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <functional>
#include <string_view>
#include <utility>

#include <imgui_internal.h> // DockBuilder API, viewport side bars
#include <implot.h>
#include <raylib.h>

#include "screenshot.hpp"
#include "session.hpp"
#include "ui.hpp"
#include "core/units.hpp"

namespace {

	// Which windows are open, as imgui.ini remembers it between runs, in a section of its own:
	//   [SigViz][Windows]
	//   Open=Spectrum
	// (ImGui saves where windows are docked, but not whether they are open: that is our flag.)
	// It lives outside App because ImGui writes the file one last time while shutting down, after
	// App is gone.
	struct OpenWindows {
		bool                     loaded = false; // imgui.ini had the section (false on the first run)
		std::vector<std::string> titles;
	};
	OpenWindows open_windows;

	void register_settings_handler() {
		if (ImGui::FindSettingsHandler("SigViz") != nullptr) {
			return;
		}
		ImGuiSettingsHandler handler;
		handler.TypeName = "SigViz";
		handler.TypeHash = ImHashStr("SigViz");
		handler.ReadOpenFn = [](ImGuiContext*, ImGuiSettingsHandler*, const char* name) -> void* {
			if (std::strcmp(name, "Windows") != 0) {
				return nullptr; // a section we don't know: skip its lines
			}
			open_windows.loaded = true;
			open_windows.titles.clear();
			return &open_windows;
		};
		handler.ReadLineFn = [](ImGuiContext*, ImGuiSettingsHandler*, void*, const char* line) {
			if (const std::string_view text = line; text.starts_with("Open=")) {
				open_windows.titles.emplace_back(text.substr(5));
			}
		};
		handler.WriteAllFn = [](ImGuiContext*, ImGuiSettingsHandler*, ImGuiTextBuffer* out) {
			out->append("[SigViz][Windows]\n");
			for (const std::string& title : open_windows.titles) {
				out->appendf("Open=%s\n", title.c_str());
			}
			out->append("\n");
		};
		ImGui::AddSettingsHandler(&handler); // copies it
	}

} // namespace

App::App() {
	register_settings_handler(); // before the first frame: that is when ImGui reads imgui.ini
}

// Every window. The order is the order in the Windows menu and of the tabs in the default layout.
std::vector<App::WindowInfo> App::windows() {
	using enum Group;
	using enum Dock;
	return {
		{ SignalViewer::title, &viewer_.open, "look at and listen to the signal; load and save", Look, Centre, true },
		{ SpectrumWindow::title, &spectrum_.open, "frequencies and levels", Look, Right, true },
		{ SpectrogramWindow::title, &spectrogram_.open, "frequencies over time", Look, RightBottom, true },
		{ CompareWindow::title, &compare_.open, "two signals side by side, A - B", Look, Centre, false },
		{ AudioWindow::title, &audio_.open, "tuner, loudness, levels", Look, Right, false },
		{ GeneratorWindow::title, &generator_.open, "make a test signal", Change, Left, false },
		{ TransformWindow::title, &transform_.open, "filter, shift, resample, demodulate, ...", Change, Left, false },
		{ LiveWindow::title, &live_.open, "microphone, radio", Change, Left, false },
		{ DigitalWindow::title, &digital_.open, "decode bits", Decode, Centre, false },
		{ BurstsWindow::title, &bursts_.open, "find transmissions", Decode, Left, false },
		{ CodingWindow::title, &coding_.open, "polar codes, interleaving", Decode, Centre, false },
		{ GuideWindow::title, &guide_.open, "lessons and puzzles: what is all this?", Learn, Left, true },
	};
}

void App::draw() {
	if (restore_windows_) {
		restore_open_windows(); // imgui.ini has been read by now (in the first NewFrame)
		restore_windows_ = false;
	}
	take_dropped_files();
	if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_P, false)) {
		palette_.open();
	}

	draw_menu_bar();
	draw_status_bar(); // before the dock space, so the windows fit above it

	const ImGuiID dockspace =
		ImGui::DockSpaceOverViewport(ImGui::GetMainViewport(), ImGuiDockNodeFlags_PassthruCentralNode);
	if (check_layout_ || reset_layout_) {
		const ImGuiDockNode* node = ImGui::DockBuilderGetNode(dockspace);
		if (reset_layout_ || node == nullptr || node->IsLeafNode()) {
			build_default_layout(dockspace);
			pick_tabs_in_ = 2; // the windows get docked during the next frame; then pick the tabs to show
		}
		check_layout_ = reset_layout_ = false;
	}

	// Live input first (it may update the signal), then the viewer: it advances the playhead the others follow.
	live_.draw(ws_);
	viewer_.draw(ws_);
	spectrum_.draw(ws_);
	spectrogram_.draw(ws_);
	compare_.draw(ws_);
	transform_.draw(ws_);
	generator_.draw(ws_);
	digital_.draw(ws_);
	guide_.draw(ws_);
	bursts_.draw(ws_);
	audio_.draw(ws_);
	coding_.draw(ws_);

	if (pick_tabs_in_ > 0 && --pick_tabs_in_ == 0) {
		ImGui::SetWindowFocus(GuideWindow::title);
		ImGui::SetWindowFocus(SpectrumWindow::title);
		ImGui::SetWindowFocus(SignalViewer::title);
	}

	if (ws_.show_window) {
		show(ws_.show_window);
	}

	palette_.draw(commands());
	draw_session_dialog();
	remember_open_windows();

	if (show_imgui_demo_) {
		ImGui::ShowDemoWindow(&show_imgui_demo_);
	}
	if (show_implot_demo_) {
		ImPlot::ShowDemoWindow(&show_implot_demo_);
	}

	ws_.end_frame();
}

void App::show(const char* title) {
	for (const WindowInfo& window : windows()) {
		if (std::strcmp(window.title, title) == 0) {
			*window.open = true;
		}
	}
	// A window that was closed only appears in the next frame; ImGui focuses windows as they appear.
	ImGui::SetWindowFocus(title);
}

// ---- which windows are open ---------------------------------------------------------------------------

void App::restore_open_windows() {
	for (const WindowInfo& window : windows()) {
		*window.open = open_windows.loaded ? std::ranges::contains(open_windows.titles, std::string_view(window.title))
		                                   : window.at_start;
	}
}

// Keeps the list that goes into imgui.ini up to date, and asks ImGui to save when it changed.
void App::remember_open_windows() {
	std::vector<std::string> titles;
	for (const WindowInfo& window : windows()) {
		if (*window.open) {
			titles.emplace_back(window.title);
		}
	}
	if (titles != open_windows.titles) {
		open_windows.titles = std::move(titles);
		ImGui::MarkIniSettingsDirty();
	}
}

// ---- files ---------------------------------------------------------------------------------------------

// Files dragged from Explorer onto the window load like "Load...".
void App::take_dropped_files() {
	if (!IsFileDropped()) {
		return;
	}
	const FilePathList files = LoadDroppedFiles();
	for (unsigned i = 0; i < files.count; ++i) {
		const std::filesystem::path path{ reinterpret_cast<const char8_t*>(files.paths[i]) }; // raylib gives UTF-8
		if (path.extension() == ".sigviz") {
			const auto loaded = session::load(ws_, path);
			message_ = loaded ? "Loaded the session " + path.filename().string() : loaded.error();
		}
		else {
			viewer_.begin_load(ws_, path);
		}
	}
	UnloadDroppedFiles(files);
	show(SignalViewer::title);
}

// The file dialog lives in the viewer (it also asks for the details raw files need), so show it too.
void App::load_signal() {
	show(SignalViewer::title);
	viewer_.open_load_dialog();
}

void App::open_session_dialog(bool save) {
	if (save) {
		session_action_ = SessionAction::Save;
		session_browser_
			.open(FileBrowser::Mode::Save, { ".sigviz" }, "All signals, the playhead and the marks.", "session.sigviz");
	}
	else {
		session_action_ = SessionAction::Load;
		session_browser_.open(FileBrowser::Mode::Open, { ".sigviz" });
	}
}

void App::draw_session_dialog() {
	const auto path = session_browser_.draw();
	if (!path) {
		return;
	}
	std::filesystem::path file = *path;
	if (file.extension() != ".sigviz") {
		file += ".sigviz";
	}
	if (session_action_ == SessionAction::Save) {
		const auto saved = session::save(ws_, file);
		message_ = saved ? "Saved the session to " + file.string() : saved.error();
	}
	else if (session_action_ == SessionAction::Load) {
		const auto loaded = session::load(ws_, file);
		message_ = loaded ? "Loaded the session " + file.filename().string() : loaded.error();
	}
	session_action_ = SessionAction::None;
}

// ---- menus, palette, status bar ---------------------------------------------------------------------

std::vector<Command> App::commands() {
	std::vector<Command> list;
	const auto           add = [&](std::string name, std::function<void()> run) {
		list.push_back({ std::move(name), std::move(run) });
	};

	add("Load a signal...", [this] { load_signal(); });
	add("Save session...", [this] { open_session_dialog(true); });
	add("Load session...", [this] { open_session_dialog(false); });
	add("Play / pause", [this] { ws_.playback.toggle(ws_.signal().duration()); });
	add("Clear selection and cursors", [this] {
		ws_.selection.reset();
		ws_.cursors = {};
	});
	add("Reset layout", [this] { reset_layout(); });

	for (const WindowInfo& window : windows()) {
		add(std::format("Show: {} ({})", window.title, window.what), [this, title = window.title] { show(title); });
	}

	for (const auto op : sig::recipe::all_ops) {
		add(std::format("Transform: {}", sig::recipe::name(op)), [this, op] {
			transform_.pick(op);
			show(TransformWindow::title);
		});
	}
	const auto topics = GuideWindow::topics();
	for (int i = 0; i < static_cast<int>(topics.size()); ++i) {
		add("Guide: " + topics[static_cast<std::size_t>(i)], [this, i] { guide_.show_topic(i); });
	}
	const auto puzzles = GuideWindow::puzzles();
	for (int i = 0; i < static_cast<int>(puzzles.size()); ++i) {
		add("Puzzle: " + puzzles[static_cast<std::size_t>(i)], [this, i] { guide_.show_puzzle(i); });
	}
	for (const TrackPtr& track : ws_.library.tracks()) {
		add("Signal: " + track->name(), [this, track] { ws_.select(track); });
	}
	return list;
}

void App::draw_menu_bar() {
	if (!ImGui::BeginMainMenuBar()) {
		return;
	}

	if (ImGui::BeginMenu("File")) {
		if (ImGui::MenuItem("Load a signal...")) {
			load_signal();
		}
		ImGui::TextDisabled("  (or drop files on the window)");
		ImGui::Separator();
		if (ImGui::MenuItem("Save session...")) {
			open_session_dialog(true);
		}
		if (ImGui::MenuItem("Load session...")) {
			open_session_dialog(false);
		}
		ImGui::Separator();
		if (ImGui::MenuItem("Find a command...", "Ctrl+P")) {
			palette_.open();
		}
		ImGui::EndMenu();
	}

	draw_windows_menu();

	if (ImGui::BeginMenu("Help")) {
		if (ImGui::MenuItem("Guide: what is all this?")) {
			show(GuideWindow::title);
		}
		if (ImGui::MenuItem("Find a command...", "Ctrl+P")) {
			palette_.open();
		}
		ImGui::SeparatorText("Viewer");
		ImGui::TextUnformatted("Drag            move the playhead");
		ImGui::TextUnformatted("Shift + drag    select a range");
		ImGui::TextUnformatted("Right-click     place cursor A / B");
		ImGui::TextUnformatted("Mouse wheel     zoom the scope");
		ImGui::TextUnformatted("Space           play / pause");
		ImGui::TextUnformatted("Esc             clear selection and cursors");
		ImGui::SeparatorText("Spectrum");
		ImGui::TextUnformatted("Right-click     marker on the nearest peak");
		ImGui::SeparatorText("Spectrogram");
		ImGui::TextUnformatted("Shift + drag    mark a band (listen / extract)");
		ImGui::SeparatorText("Plots");
		ImGui::TextUnformatted("Drag / wheel    pan / zoom");
		ImGui::TextUnformatted("Double-click    fit to data");
		ImGui::Separator();
		ImGui::MenuItem("ImGui demo", nullptr, &show_imgui_demo_);
		ImGui::MenuItem("ImPlot demo", nullptr, &show_implot_demo_);
		ImGui::EndMenu();
	}

	ImGui::EndMainMenuBar();
}

// The windows by what they are for, each with a tooltip saying what it does.
void App::draw_windows_menu() {
	if (!ImGui::BeginMenu("Windows")) {
		return;
	}
	constexpr std::array<std::pair<Group, const char*>, 4> sections{ {
		{ Group::Look, "Look and listen" },
		{ Group::Change, "Make and change signals" },
		{ Group::Decode, "Decode" },
		{ Group::Learn, "Learn" },
	} };
	const auto                                             all = windows();
	for (const auto& [group, heading] : sections) {
		ImGui::SeparatorText(heading);
		for (const WindowInfo& window : all) {
			if (window.group == group) {
				ImGui::MenuItem(window.title, nullptr, window.open);
				ui::explain(window.what);
			}
		}
	}
	ImGui::Separator();
	if (ImGui::MenuItem("Reset layout")) {
		reset_layout();
	}
	ui::explain("Puts every window back in its place and opens the ones shown on the first start.");
	ImGui::EndMenu();
}

// One line along the bottom: what the mouse points at, the current signal, and the latest message.
void App::draw_status_bar() {
	const ImGuiWindowFlags flags =
		ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_MenuBar;
	if (!ImGui::BeginViewportSideBar(
			"##status",
			ImGui::GetMainViewport(),
			ImGuiDir_Down,
			ImGui::GetFrameHeight(),
			flags
		)) {
		ImGui::End();
		return;
	}
	if (ImGui::BeginMenuBar()) {
		const sig::Signal& signal = ws_.signal();
		std::string        text = std::format(
			"{}  |  {}, {}, {:.2f} s",
			ws_.current->name(),
			signal.is_iq() ? "I/Q" : "real",
			sig::format_hz(signal.sample_rate),
			signal.duration()
		);
		if (signal.center_hz != 0.0) {
			text += ", tuned to " + sig::format_hz(signal.center_hz);
		}
		ImGui::TextUnformatted(text.c_str());

		// What the mouse points at, in whichever window.
		if (const auto& t = ws_.hover.seconds; t && *t >= 0.0 && *t < signal.duration()) {
			const auto z = signal.complex_at(static_cast<std::size_t>(*t * signal.sample_rate));
			ImGui::SameLine(0.0f, ui::em(2.0f));
			ImGui::TextDisabled("t %s", sig::format_seconds(*t).c_str());
			ImGui::SameLine();
			if (signal.is_iq()) {
				ImGui::TextDisabled("I %+.4f  Q %+.4f  |z| %.4f", z.real(), z.imag(), std::abs(z));
			}
			else {
				ImGui::TextDisabled("value %+.4f", z.real());
			}
		}
		if (const auto& hz = ws_.hover.hz) {
			ImGui::SameLine(0.0f, ui::em(2.0f));
			ImGui::TextDisabled("f %s", sig::format_hz(*hz).c_str());
		}

		const std::string& note = !screenshot::last_message().empty() ? screenshot::last_message() : message_;
		const std::string  right = note.empty() ? "Ctrl+P: find a command" : note;
		ImGui::SameLine(
			std::max(
				ImGui::GetCursorPosX() + ui::em(2.0f),
				ImGui::GetWindowWidth() - ImGui::CalcTextSize(right.c_str()).x - ui::em(1.0f)
			)
		);
		ImGui::TextDisabled("%s", right.c_str());
		ImGui::EndMenuBar();
	}
	ImGui::End();
}

// Puts every window back in its default place (see build_default_layout), and opens the ones the app
// starts with. Windows that are open stay open: they just move to their place.
void App::reset_layout() {
	for (const WindowInfo& window : windows()) {
		*window.open = *window.open || window.at_start;
	}
	reset_layout_ = true;
}

// Making and changing signals (and the Guide) on the left, the viewer in the middle with the other
// big windows as tabs behind it, Spectrum above Spectrogram on the right. Closed windows get a place
// too: that is where they appear when opened.
void App::build_default_layout(ImGuiID dockspace) {
	ImGui::DockBuilderRemoveNode(dockspace);
	ImGui::DockBuilderAddNode(dockspace, ImGuiDockNodeFlags_DockSpace);
	ImGui::DockBuilderSetNodeSize(dockspace, ImGui::GetMainViewport()->WorkSize);

	ImGuiID       centre = dockspace;
	const ImGuiID left = ImGui::DockBuilderSplitNode(centre, ImGuiDir_Left, 0.22f, nullptr, &centre);
	ImGuiID       right = ImGui::DockBuilderSplitNode(centre, ImGuiDir_Right, 0.38f, nullptr, &centre);
	const ImGuiID right_bottom = ImGui::DockBuilderSplitNode(right, ImGuiDir_Down, 0.5f, nullptr, &right);

	for (const WindowInfo& window : windows()) {
		switch (window.dock) {
		case Dock::Left:        ImGui::DockBuilderDockWindow(window.title, left); break;
		case Dock::Centre:      ImGui::DockBuilderDockWindow(window.title, centre); break;
		case Dock::Right:       ImGui::DockBuilderDockWindow(window.title, right); break;
		case Dock::RightBottom: ImGui::DockBuilderDockWindow(window.title, right_bottom); break;
		}
	}
	ImGui::DockBuilderFinish(dockspace);
}
