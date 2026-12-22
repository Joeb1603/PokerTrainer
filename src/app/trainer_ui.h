#pragma once

#include <cstddef>
#include <string>
#include <tuple>
#include <utility>

#include "app/setup_panel.h"
#include "controller/game_controller.h"

struct ImFont;
struct ImDrawList;
struct ImVec2;

namespace poker {

// A hand-log action code ("X", "C40", "R120") in the advice's wording ("CHECK",
// "CALL 40", "RAISE to 120"). Unknown codes come back unchanged.
std::string action_code_text(const std::string& code);

// A stack in chips and big blinds, e.g. "1980 (99 BB)" or "250 (12.5 BB)".
std::string stack_text(int chips, int big_blind);

struct UiFonts {
    ImFont* regular = nullptr;
    ImFont* bold = nullptr;
};

// Draws the table and handles input. It sees the game only through IGameController,
// and holds no game state of its own apart from the raise slider.
class TrainerUi {
public:
    TrainerUi(IGameController& controller, UiFonts fonts, float scale);

    // Call once a frame, between ImGui::NewFrame and ImGui::Render.
    void draw();

    // Which line the advisor panel and Play GTO follow (the "Advice:" selector).
    // Generic player types applied to every opponent, never a seat's identity.
    void set_advice_focus(Archetype focus) { advice_focus_ = focus; }
    Archetype advice_focus() const { return advice_focus_; }

    // Quiz mode: Hero decides without the advice (its panel, Play GTO and the solver are
    // hidden), and each decision is then reviewed against Baseline, with a running score.
    void set_quiz_mode(bool on) { quiz_mode_ = on; }
    bool quiz_mode() const { return quiz_mode_; }

    // The "New Game" screen. New Session and Start New Game open it; its Start sets the
    // game setup (and random personalities) and starts a new session. While it is
    // open, nothing behind it reacts, and the caller should pause the game clock.
    void open_setup(bool can_cancel = true);
    bool setup_open() const { return setup_panel_.is_open(); }
    // Counts presses of Start on the New Game screen, so the app can save the choice.
    int setups_started() const { return setups_started_; }
    const SetupPanel& setup_panel() const { return setup_panel_; }
    SetupPanel& setup_panel() { return setup_panel_; }  // For tests (SetupPanel::set_record_rects)

private:
    void draw_table(float x, float y, float w, float h);
    void draw_seat(ImDrawList* dl, const SeatSnapshot& seat, int index, const ImVec2& center, const ImVec2& table_center);
    void draw_center(ImDrawList* dl, const ImVec2& center, float table_h);
    void draw_console(float x, float y, float w, float h);
    void draw_sidebar(float x, float y, float w, float h);
    void draw_advice_selector();
    // The "Random personalities" checkbox, which applies from the next session.
    void draw_random_personalities_toggle();
    void draw_quiz_toggle();
    void draw_advisor();
    void draw_reviews();  // Quiz mode: this hand's decisions, graded, and the session's score
    // compact: the reasoning goes into the heading's tooltip (solver mode, to make room).
    void draw_advisor_body(bool compact);
    // The selected archetype line, or nullptr for Baseline (also when the hint has
    // no lines, so the advice falls back to Baseline).
    const AdviceLine* selected_line(const HintRecommendation& hint) const;
    // Solver mode: the checkbox beside the advisor toggle, and the section at the
    // bottom of the advisor panel.
    void draw_solver_toggle();
    void draw_solver();
    // The finished solve for Hero's current decision, when Play GTO should follow it:
    // solver mode on, the advisor shown and Baseline selected (the solver assumes
    // Baseline ranges). Otherwise nullptr, and the heuristic line is played.
    const SolverAdvice* solver_advice() const;
    void draw_action_log();
    void draw_level_line(float x, float y);
    void draw_setup();
    void handle_shortcuts();
    // Whether a click that pressed a console button was meant for it. The console's
    // buttons change under the mouse as the hand moves on, so the second click of a
    // double-click on Next Hand would fold the new hand: a click that continues a
    // double-click begun over other buttons is ignored.
    bool click_was_meant() const;

    float u(float value) const { return value * scale_; }

    IGameController& controller_;
    UiFonts fonts_;
    float scale_;

    // Off keeps the advice hidden, including from the Play GTO button.
    bool show_advisor_ = true;
    Archetype advice_focus_ = Archetype::Baseline;  // UI-only state
    bool quiz_mode_ = false;
    int raise_to_ = 0;
    // Identifies the current decision, so the slider resets once for each one.
    std::pair<int, std::size_t> raise_key_{-1, 0};
    double decision_shown_at_ = 0.0;  // ImGui time, for action keys (see kKeyGuardSeconds)
    // What the console's buttons depend on: phase, hand, actions so far, early fold armed.
    using ConsoleKey = std::tuple<ControllerPhase, int, std::size_t, bool>;
    ConsoleKey console_key() const;
    ConsoleKey clicked_over_;  // As of the first click of the latest click or double-click
    std::size_t log_lines_seen_ = 0;
    SetupPanel setup_panel_;
    int setups_started_ = 0;
};

}  // namespace poker
