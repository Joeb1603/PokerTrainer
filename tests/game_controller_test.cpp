#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <fstream>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "bots/bots.h"
#include "controller/bot_names.h"
#include "controller/local_game_controller.h"

using namespace poker;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

std::vector<json> read_json_lines(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::vector<json> lines;
    for (std::string line; std::getline(in, line);) lines.push_back(json::parse(line));
    return lines;
}

Action passive(const LegalActions& legal) {
    return {legal.allows(ActionType::Check) ? ActionType::Check : ActionType::Call};
}

class Controller : public ::testing::Test {
protected:
    void SetUp() override {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        dir_ = fs::temp_directory_path() / (std::string("poker_controller_") + info->name());
        fs::remove_all(dir_);
    }
    void TearDown() override {
        std::error_code ignored;
        fs::remove_all(dir_, ignored);
    }

    ControllerOptions options(std::uint64_t seed = 42) const {
        ControllerOptions o;
        o.seed = seed;
        o.log_dir = dir_;
        o.instant_play = true;
        o.bot_rollouts = 60;
        o.advisor_rollouts = 60;
        return o;
    }

    fs::path hands() const { return dir_ / "hand_history.jsonl"; }
    fs::path sessions() const { return dir_ / "session_summary.jsonl"; }

    fs::path dir_;
};

// Plays until the hand is complete, with Hero choosing via `hero`.
template <typename Hero>
void play_hand_out(IGameController& c, Hero hero) {
    c.tick(0.0);
    for (int guard = 0; guard < 500; ++guard) {
        const TableSnapshot& s = c.snapshot();
        if (s.phase == ControllerPhase::HandComplete || s.phase == ControllerPhase::SessionOver) return;
        if (s.phase == ControllerPhase::HeroToAct) {
            ASSERT_TRUE(c.submit_hero_action(hero(s)));
        }
        c.tick(0.0);
    }
    FAIL() << "hand did not finish";
}

void expect_no_hidden_text(const TableSnapshot& s) {
    for (const SeatSnapshot& seat : s.seats) EXPECT_EQ(seat.name.find("Shift:"), std::string::npos);
    for (const std::string& line : s.action_log) EXPECT_EQ(line.find("Shift:"), std::string::npos) << line;
    for (const PayoutLine& line : s.payouts) EXPECT_EQ(line.name.find("Shift:"), std::string::npos);
}

}  // namespace

// --- Hidden information ------------------------------------------------------

TEST_F(Controller, OpponentCardsHiddenUntilShowdownAndShifterNameNeverChanges) {
    LocalGameController c(options());
    int showdowns = 0;
    int fold_wins = 0;

    for (int hand = 0; hand < 60; ++hand) {
        for (int guard = 0; guard < 500; ++guard) {
            const TableSnapshot& s = c.snapshot();
            expect_no_hidden_text(s);
            EXPECT_EQ(s.seats[5].name, "Shifter");
            if (s.phase == ControllerPhase::HandComplete || s.phase == ControllerPhase::SessionOver) break;

            for (int seat = 1; seat < kMaxSeats; ++seat) {
                EXPECT_FALSE(s.seats[seat].visible_hole.has_value()) << "seat " << seat << " shown mid-hand";
            }
            if (s.phase == ControllerPhase::HeroToAct) {
                EXPECT_TRUE(s.seats[kHeroSeat].visible_hole.has_value());
                ASSERT_TRUE(c.submit_hero_action(passive(s.legal)));
            }
            c.tick(0.0);
        }

        const TableSnapshot& s = c.snapshot();
        expect_no_hidden_text(s);
        ASSERT_FALSE(s.payouts.empty());
        if (s.showdown) {
            ++showdowns;
            int shown = 0;
            for (int seat = 0; seat < kMaxSeats; ++seat) {
                if (s.seats[seat].holds_cards) {
                    ++shown;
                    EXPECT_TRUE(s.seats[seat].visible_hole.has_value());
                    EXPECT_TRUE(s.seats[seat].shown_hand.has_value());
                } else if (seat != kHeroSeat) {
                    EXPECT_FALSE(s.seats[seat].visible_hole.has_value()) << "folded hand was shown";
                }
            }
            EXPECT_GE(shown, 2);
        } else {
            ++fold_wins;
            for (int seat = 1; seat < kMaxSeats; ++seat) {
                EXPECT_FALSE(s.seats[seat].visible_hole.has_value()) << "fold win exposed cards";
            }
        }
        if (s.phase == ControllerPhase::SessionOver) {
            c.new_session();  // Hero calls everything, so busts often
        } else {
            ASSERT_TRUE(c.next_hand());
        }
    }
    EXPECT_GT(showdowns, 0);
    EXPECT_GT(fold_wins, 0);
}

// --- Showdown results ----------------------------------------------------------

namespace {

std::string five_ranks(const std::array<Card, 5>& five) {
    std::string out;
    for (const Card& c : five) out += c.to_string()[0];
    return out;
}

}  // namespace

TEST_F(Controller, ShowdownResultsMarkSplitPotsAndKickers) {
    // Hero calls everything, so showdowns are common. Plays until both a split pot and
    // a win on kickers have appeared, checking every showdown along the way.
    LocalGameController c(options(7));
    int splits = 0;
    int kickers = 0;
    for (int hand = 0; hand < 600 && (splits == 0 || kickers == 0); ++hand) {
        play_hand_out(c, [](const TableSnapshot& s) { return passive(s.legal); });
        const TableSnapshot& s = c.snapshot();

        for (const SeatSnapshot& seat : s.seats) {
            EXPECT_EQ(seat.shown_five.has_value(), s.showdown && seat.shown_hand.has_value()) << seat.name;
        }
        for (const PayoutLine& line : s.payouts) {
            const auto me = std::find_if(s.seats.begin(), s.seats.end(),
                                         [&](const SeatSnapshot& seat) { return seat.name == line.name; });
            ASSERT_NE(me, s.seats.end());
            EXPECT_NE(std::find(s.action_log.begin(), s.action_log.end(), describe_payout(line)), s.action_log.end());
            if (!s.showdown) {
                EXPECT_FALSE(line.split);
                EXPECT_FALSE(line.kicker_note);
                continue;
            }
            ASSERT_TRUE(me->shown_five);
            if (line.split) {
                ++splits;
                // Someone else won chips with exactly the same five ranks.
                const bool partner = std::any_of(s.payouts.begin(), s.payouts.end(), [&](const PayoutLine& other) {
                    if (other.name == line.name) return false;
                    const auto them = std::find_if(s.seats.begin(), s.seats.end(),
                                                   [&](const SeatSnapshot& seat) { return seat.name == other.name; });
                    return them->shown_five && five_ranks(*them->shown_five) == five_ranks(*me->shown_five);
                });
                EXPECT_TRUE(partner) << describe_payout(line);
                EXPECT_NE(describe_payout(line).find("(split pot"), std::string::npos);
            }
            if (line.kicker_note) {
                ++kickers;
                // A beaten shown hand had the same name but different cards.
                const bool beaten = std::any_of(s.seats.begin(), s.seats.end(), [&](const SeatSnapshot& seat) {
                    return seat.name != line.name && seat.shown_hand == me->shown_hand && seat.shown_five &&
                           five_ranks(*seat.shown_five) != five_ranks(*me->shown_five);
                });
                EXPECT_TRUE(beaten) << describe_payout(line);
                EXPECT_NE(line.kicker_note->find(" kicker beats "), std::string::npos);
            }
        }

        if (s.phase == ControllerPhase::SessionOver) {
            c.new_session();
        } else {
            ASSERT_TRUE(c.next_hand());
        }
    }
    EXPECT_GT(splits, 0);
    EXPECT_GT(kickers, 0);

    // The hand log keeps its plain hand names.
    for (const json& line : read_json_lines(hands())) {
        for (const json& win : line["win"]) {
            if (!win.contains("hand")) continue;
            const std::string name = win["hand"].get<std::string>();
            EXPECT_EQ(name.find("kicker"), std::string::npos);
            EXPECT_EQ(name.find("split"), std::string::npos);
        }
    }
}

TEST(DescribePayout, AddsSplitAndKickerNotes) {
    PayoutLine line;
    line.name = "Hero";
    line.amount = 150;
    line.hand = "Ten-High Straight";
    EXPECT_EQ(describe_payout(line), "Hero wins 150 with Ten-High Straight");
    line.split = true;
    EXPECT_EQ(describe_payout(line), "Hero wins 150 with Ten-High Straight (split pot)");
    line.kicker_note = "Ace kicker beats Queen";
    EXPECT_EQ(describe_payout(line), "Hero wins 150 with Ten-High Straight (split pot; Ace kicker beats Queen)");
    PayoutLine fold_win;
    fold_win.name = "Nit";
    fold_win.amount = 30;
    EXPECT_EQ(describe_payout(fold_win), "Nit wins 30");
}

// --- Pacing ------------------------------------------------------------------

TEST_F(Controller, BotsActOnlyAfterTheDelayOneAtATime) {
    ControllerOptions o = options();
    o.instant_play = false;
    o.bot_delay_ms = 400.0;

    // Find a seed where bots act first, so Hero's turn does not hide the pacing.
    for (std::uint64_t seed = 1; seed < 50; ++seed) {
        o.seed = seed;
        LocalGameController c(o);
        if (c.snapshot().phase != ControllerPhase::BotToAct) continue;

        const std::size_t before = c.snapshot().action_log.size();
        c.tick(399.0);
        EXPECT_EQ(c.snapshot().action_log.size(), before);
        c.tick(1.0);
        EXPECT_EQ(c.snapshot().action_log.size(), before + 1);
        c.tick(100000.0);  // A stalled frame still moves one bot only
        EXPECT_LE(c.snapshot().action_log.size(), before + 2);
        return;
    }
    FAIL() << "no seed with a bot first to act";
}

TEST_F(Controller, InstantPlayRunsToHeroOrEndOfHandInOneTick) {
    LocalGameController c(options());
    c.tick(0.0);
    EXPECT_NE(c.snapshot().phase, ControllerPhase::BotToAct);
}

TEST_F(Controller, DelaySettingsAreAdjustable) {
    LocalGameController c(options());
    c.set_bot_delay_ms(150.0);
    c.set_instant_play(false);
    EXPECT_DOUBLE_EQ(c.bot_delay_ms(), 150.0);
    EXPECT_FALSE(c.instant_play());
}

TEST_F(Controller, HandStaysPausedUntilNextHand) {
    LocalGameController c(options());
    play_hand_out(c, [](const TableSnapshot& s) { return passive(s.legal); });
    ASSERT_EQ(c.snapshot().phase, ControllerPhase::HandComplete);

    const int hand = c.snapshot().hand_number;
    c.tick(100000.0);
    EXPECT_EQ(c.snapshot().phase, ControllerPhase::HandComplete);
    EXPECT_EQ(c.snapshot().hand_number, hand);
    EXPECT_FALSE(c.snapshot().payouts.empty());

    ASSERT_TRUE(c.next_hand());
    EXPECT_EQ(c.snapshot().hand_number, hand + 1);
    EXPECT_NE(c.snapshot().phase, ControllerPhase::HandComplete);
}

// --- Hero actions ------------------------------------------------------------

TEST_F(Controller, HeroActionsAreValidated) {
    LocalGameController c(options());
    EXPECT_FALSE(c.next_hand());

    c.tick(0.0);
    while (c.snapshot().phase == ControllerPhase::HandComplete) {
        ASSERT_TRUE(c.next_hand());
        c.tick(0.0);
    }
    ASSERT_EQ(c.snapshot().phase, ControllerPhase::HeroToAct);

    const TableSnapshot& s = c.snapshot();
    ASSERT_TRUE(s.hint.has_value());
    EXPECT_TRUE(s.legal.allows(s.hint->action.type));
    EXPECT_FALSE(c.submit_hero_action({ActionType::Raise, s.legal.max_raise_to + 1}));
    EXPECT_EQ(c.snapshot().phase, ControllerPhase::HeroToAct);

    EXPECT_TRUE(c.submit_hero_action({ActionType::Fold}));
    EXPECT_FALSE(c.submit_hero_action({ActionType::Fold}));  // No longer Hero's turn
    EXPECT_FALSE(c.snapshot().hint.has_value());
    EXPECT_EQ(c.snapshot().legal.mask, 0);
}

TEST_F(Controller, QuickBetsAreSizedFromThePotAfterCallingAndClamped) {
    LegalActions facing;
    facing.mask = 1u << static_cast<unsigned>(ActionType::Raise);
    facing.call_amount = 100;
    facing.min_raise_to = 200;
    facing.max_raise_to = 1000;
    // Pot 300 including a 100 bet: 400 after calling, so a pot raise goes to 100 + 400.
    EXPECT_EQ(quick_bet_to(facing, 100, 300, 1.0, facing.max_raise_to), 500);
    EXPECT_EQ(quick_bet_to(facing, 100, 300, 0.5, facing.max_raise_to), 300);
    EXPECT_EQ(quick_bet_to(facing, 100, 300, 0.75, facing.max_raise_to), 400);
    EXPECT_EQ(quick_bet_to(facing, 100, 300, 0.0, facing.max_raise_to), 200);  // Min clamps up
    EXPECT_EQ(quick_bet_to(facing, 100, 300, 10.0, facing.max_raise_to), 1000);  // Stack clamps down

    LegalActions unbet;
    unbet.mask = 1u << static_cast<unsigned>(ActionType::Bet);
    unbet.min_raise_to = 20;
    unbet.max_raise_to = 1000;
    EXPECT_EQ(quick_bet_to(unbet, 0, 200, 0.5, unbet.max_raise_to), 100);
    EXPECT_EQ(quick_bet_to(unbet, 0, 200, 1.0, unbet.max_raise_to), 200);

    EXPECT_EQ(quick_bet_to(LegalActions{}, 0, 200, 1.0, 0), 0);

    // A short opponent caps the size, but never below the legal minimum.
    EXPECT_EQ(quick_bet_to(facing, 100, 300, 1.0, 350), 350);
    EXPECT_EQ(quick_bet_to(facing, 100, 300, 1.0, 150), 200);
}

TEST_F(Controller, BetPercentRoundTripsWithQuickBets) {
    LegalActions facing;
    facing.mask = 1u << static_cast<unsigned>(ActionType::Raise);
    facing.call_amount = 100;
    facing.min_raise_to = 200;
    facing.max_raise_to = 100000;
    LegalActions unbet;
    unbet.mask = 1u << static_cast<unsigned>(ActionType::Bet);
    unbet.min_raise_to = 20;
    unbet.max_raise_to = 100000;

    for (const int percent : {50, 75, 100, 150, 300}) {
        const double fraction = percent / 100.0;
        EXPECT_EQ(bet_pot_percent(facing, 100, 300, quick_bet_to(facing, 100, 300, fraction, facing.max_raise_to)), percent);
        EXPECT_EQ(bet_pot_percent(unbet, 0, 200, quick_bet_to(unbet, 0, 200, fraction, unbet.max_raise_to)), percent);
    }
    // Rounding of the chips stays within a percent on a small pot, and clamping is reported as it is.
    EXPECT_NEAR(bet_pot_percent(unbet, 0, 35, quick_bet_to(unbet, 0, 35, 0.75, unbet.max_raise_to)), 75, 1);
    EXPECT_EQ(bet_pot_percent(facing, 100, 300, quick_bet_to(facing, 100, 300, 0.0, facing.max_raise_to)), 25);  // Minimum raise
    EXPECT_EQ(bet_pot_percent(LegalActions{}, 0, 0, 100), 0);
}

// --- Current hand name -------------------------------------------------------

TEST_F(Controller, HeroHandNameShowsFromTheFlopUntilHeroFolds) {
    LocalGameController c(options());
    int named = 0;
    for (int hand = 0; hand < 40; ++hand) {
        for (int guard = 0; guard < 500; ++guard) {
            c.tick(0.0);
            const TableSnapshot& s = c.snapshot();
            const SeatSnapshot& hero = s.seats[kHeroSeat];
            if (s.board.size() < 3 || hero.status == SeatStatus::Folded) {
                EXPECT_FALSE(s.hero_hand.has_value());
            } else {
                ASSERT_TRUE(s.hero_hand.has_value());
                std::vector<Card> cards(hero.visible_hole->begin(), hero.visible_hole->end());
                cards.insert(cards.end(), s.board.begin(), s.board.end());
                EXPECT_EQ(*s.hero_hand, describe_made_hand(evaluate(cards)));
                ++named;
            }
            if (s.phase == ControllerPhase::HandComplete || s.phase == ControllerPhase::SessionOver) break;
            if (s.phase == ControllerPhase::HeroToAct) {
                // Fold some flops, so a named hand is seen to clear.
                const bool fold = !s.board.empty() && hand % 3 == 0 && !s.legal.allows(ActionType::Check);
                ASSERT_TRUE(c.submit_hero_action(fold ? Action{ActionType::Fold} : passive(s.legal)));
            }
        }
        if (c.snapshot().phase == ControllerPhase::SessionOver) c.new_session();
        else ASSERT_TRUE(c.next_hand());
    }
    EXPECT_GT(named, 0);
}

// --- Play GTO ----------------------------------------------------------------

TEST_F(Controller, PlayingEveryHintLogsNoMistakes) {
    {
        LocalGameController c(options());
        for (int hand = 0; hand < 30; ++hand) {
            play_hand_out(c, [](const TableSnapshot& s) { return s.hint->action; });
            EXPECT_TRUE(c.snapshot().hand_mistakes.empty());
            if (c.snapshot().phase == ControllerPhase::SessionOver) c.new_session();
            else ASSERT_TRUE(c.next_hand());
        }
    }
    for (const json& line : read_json_lines(hands())) EXPECT_TRUE(line["hero_mistakes"].empty()) << line.dump();
}

// --- Early fold --------------------------------------------------------------

namespace {

std::vector<std::string> log_without_session_ids(const fs::path& path) {
    std::vector<std::string> out;
    for (json line : read_json_lines(path)) {
        line.erase("session_id");
        out.push_back(line.dump());
    }
    return out;
}

// Runs the bots until something other than a bot is up, whatever the delay.
void run_bots(IGameController& c) {
    for (int guard = 0; guard < 50 && c.snapshot().phase == ControllerPhase::BotToAct; ++guard) c.tick(1e9);
}

}  // namespace

TEST_F(Controller, EarlyFoldPlaysAndLogsExactlyLikeFoldingAtHerosTurn) {
    ControllerOptions base = options();
    base.instant_play = false;
    int compared = 0;

    for (std::uint64_t seed = 1; seed < 60 && compared < 5; ++seed) {
        ControllerOptions early = base;
        early.seed = seed;
        early.log_dir = dir_ / ("early" + std::to_string(seed));
        ControllerOptions manual = early;
        manual.log_dir = dir_ / ("manual" + std::to_string(seed));
        std::vector<std::string> early_actions;
        std::vector<std::string> manual_actions;
        {
            LocalGameController a(early);
            if (!a.snapshot().can_fold_early) continue;
            ASSERT_TRUE(a.set_early_fold(true));
            EXPECT_TRUE(a.snapshot().early_fold_armed);
            a.tick(0.0);
            if (a.snapshot().phase == ControllerPhase::HeroToAct) continue;  // A free check: tested below
            EXPECT_EQ(a.snapshot().seats[kHeroSeat].status, SeatStatus::Folded);
            EXPECT_FALSE(a.snapshot().early_fold_armed);
            run_bots(a);

            LocalGameController b(manual);
            run_bots(b);
            ASSERT_EQ(b.snapshot().phase, ControllerPhase::HeroToAct);
            ASSERT_TRUE(b.submit_hero_action({ActionType::Fold}));
            run_bots(b);

            early_actions = a.snapshot().action_log;
            manual_actions = b.snapshot().action_log;
        }
        EXPECT_EQ(early_actions, manual_actions);
        const auto early_log = log_without_session_ids(early.log_dir / "hand_history.jsonl");
        ASSERT_EQ(early_log.size(), 1u);
        EXPECT_EQ(early_log, log_without_session_ids(manual.log_dir / "hand_history.jsonl"));
        ++compared;
    }
    EXPECT_EQ(compared, 5);
}

TEST_F(Controller, EarlyFoldSkipsTheDelayOnlyWhileArmed) {
    ControllerOptions o = options();
    o.instant_play = false;
    o.bot_delay_ms = 400.0;

    for (std::uint64_t seed = 1; seed < 100; ++seed) {
        o.seed = seed;
        LocalGameController c(o);
        if (!c.snapshot().can_fold_early) continue;

        ASSERT_TRUE(c.set_early_fold(true));
        c.tick(0.0);
        EXPECT_DOUBLE_EQ(c.bot_delay_ms(), 400.0);
        EXPECT_FALSE(c.instant_play());
        // Needs bots still to act after Hero's fold, to see the delay come back.
        if (c.snapshot().seats[kHeroSeat].status != SeatStatus::Folded || c.snapshot().phase != ControllerPhase::BotToAct) continue;

        const std::size_t before = c.snapshot().action_log.size();
        c.tick(399.0);
        EXPECT_EQ(c.snapshot().action_log.size(), before);
        c.tick(1.0);
        EXPECT_EQ(c.snapshot().action_log.size(), before + 1);
        return;
    }
    FAIL() << "no seed with bots acting both before and after Hero";
}

TEST_F(Controller, CancellingAnEarlyFoldRestoresPacing) {
    ControllerOptions o = options();
    o.instant_play = false;
    o.bot_delay_ms = 400.0;

    for (std::uint64_t seed = 1; seed < 50; ++seed) {
        o.seed = seed;
        LocalGameController c(o);
        if (!c.snapshot().can_fold_early) continue;

        const std::size_t before = c.snapshot().action_log.size();
        ASSERT_TRUE(c.set_early_fold(true));
        ASSERT_TRUE(c.set_early_fold(false));
        EXPECT_FALSE(c.snapshot().early_fold_armed);
        c.tick(399.0);
        EXPECT_EQ(c.snapshot().action_log.size(), before);
        c.tick(1.0);
        EXPECT_EQ(c.snapshot().action_log.size(), before + 1);

        run_bots(c);
        EXPECT_NE(c.snapshot().seats[kHeroSeat].status, SeatStatus::Folded);
        return;
    }
    FAIL() << "no seed with a bot first to act";
}

TEST_F(Controller, EarlyFoldBecomesADecisionWhenHeroCouldCheckForFree) {
    ControllerOptions o = options();
    o.instant_play = false;
    LocalGameController c(o);

    for (int step = 0; step < 20000; ++step) {
        const TableSnapshot& s = c.snapshot();
        if (s.phase == ControllerPhase::SessionOver) {
            c.new_session();
        } else if (s.phase == ControllerPhase::HandComplete) {
            ASSERT_TRUE(c.next_hand());
        } else if (s.phase == ControllerPhase::HeroToAct) {
            ASSERT_TRUE(c.submit_hero_action(passive(s.legal)));
        } else if (s.can_fold_early) {
            ASSERT_TRUE(c.set_early_fold(true));
            c.tick(0.0);
            const TableSnapshot& after = c.snapshot();
            EXPECT_FALSE(after.early_fold_armed);
            if (after.phase == ControllerPhase::HeroToAct) {
                EXPECT_TRUE(after.legal.allows(ActionType::Check));
                EXPECT_EQ(after.seats[kHeroSeat].status, SeatStatus::Active);
                return;
            }
        } else {
            c.tick(1e9);
        }
    }
    FAIL() << "never reached a free check with an early fold armed";
}

TEST_F(Controller, EarlyFoldIsRefusedAtHerosTurnAndDoesNotCarryOver) {
    ControllerOptions o = options();
    o.instant_play = false;

    for (std::uint64_t seed = 1; seed < 50; ++seed) {
        o.seed = seed;
        LocalGameController c(o);
        if (!c.snapshot().can_fold_early) {
            EXPECT_FALSE(c.set_early_fold(true));  // Hero is first to act
            EXPECT_FALSE(c.snapshot().early_fold_armed);
            continue;
        }

        ASSERT_TRUE(c.set_early_fold(true));
        c.new_session();
        EXPECT_FALSE(c.snapshot().early_fold_armed);

        for (int hand = 0; hand < 3; ++hand) {
            if (c.snapshot().can_fold_early) {
                ASSERT_TRUE(c.set_early_fold(true));
                c.tick(0.0);
            }
            for (int guard = 0; guard < 500; ++guard) {
                const TableSnapshot& s = c.snapshot();
                if (s.phase == ControllerPhase::HandComplete || s.phase == ControllerPhase::SessionOver) break;
                if (s.phase == ControllerPhase::HeroToAct) { ASSERT_TRUE(c.submit_hero_action(passive(s.legal))); }
                run_bots(c);
            }
            ASSERT_NE(c.snapshot().phase, ControllerPhase::BotToAct);
            ASSERT_NE(c.snapshot().phase, ControllerPhase::HeroToAct);
            EXPECT_FALSE(c.snapshot().early_fold_armed);
            EXPECT_FALSE(c.snapshot().can_fold_early);
            EXPECT_FALSE(c.set_early_fold(true));
            if (c.snapshot().phase == ControllerPhase::SessionOver) c.new_session();
            else ASSERT_TRUE(c.next_hand());
            EXPECT_FALSE(c.snapshot().early_fold_armed);
            EXPECT_EQ(c.snapshot().seats[kHeroSeat].status, SeatStatus::Active);
        }
        return;
    }
    FAIL() << "no seed with a bot first to act";
}

// --- Revealing bot hands -----------------------------------------------------

TEST_F(Controller, RevealShowsHerosOwnFoldedCards) {
    LocalGameController c(options());
    int folded_hands = 0;
    for (int hand = 0; hand < 20; ++hand) {
        std::optional<std::array<Card, 2>> dealt;
        play_hand_out(c, [&](const TableSnapshot& s) {
            dealt = s.seats[kHeroSeat].visible_hole;
            return Action{s.legal.allows(ActionType::Check) ? ActionType::Check : ActionType::Fold};
        });
        const TableSnapshot before = c.snapshot();
        const SeatSnapshot& hero_before = before.seats[kHeroSeat];
        if (hero_before.status == SeatStatus::Folded && dealt) {
            ++folded_hands;
            EXPECT_FALSE(hero_before.holds_cards);
            EXPECT_TRUE(hero_before.revealed_after_fold);  // Hero's own cards never leave the table
            ASSERT_TRUE(hero_before.visible_hole);
            EXPECT_EQ(*hero_before.visible_hole, *dealt);

            ASSERT_TRUE(c.reveal_bot_hands());
            const SeatSnapshot& hero = c.snapshot().seats[kHeroSeat];
            EXPECT_TRUE(hero.revealed_after_fold);
            ASSERT_TRUE(hero.visible_hole);
            EXPECT_EQ(*hero.visible_hole, *dealt);
            EXPECT_EQ(hero.won, hero_before.won);
            EXPECT_EQ(hero.shown_hand, hero_before.shown_hand);
        }
        if (c.snapshot().phase == ControllerPhase::SessionOver) {
            c.new_session();
        } else {
            ASSERT_TRUE(c.next_hand());
        }
        EXPECT_FALSE(c.snapshot().seats[kHeroSeat].revealed_after_fold);
    }
    EXPECT_GT(folded_hands, 0);
}

TEST_F(Controller, HerosFoldedCardsStayVisibleMidHandWhileBotsStayHidden) {
    // Paced bots, one per tick, so the hand can be seen going on after Hero's fold.
    ControllerOptions o = options();
    o.instant_play = false;
    o.bot_delay_ms = 400.0;
    LocalGameController c(o);
    int checked = 0;
    for (int hand = 0; hand < 30 && checked < 5; ++hand) {
        std::optional<std::array<Card, 2>> dealt;
        bool folded = false;
        for (int guard = 0; guard < 500; ++guard) {
            const TableSnapshot& s = c.snapshot();
            if (s.phase == ControllerPhase::HandComplete || s.phase == ControllerPhase::SessionOver) break;
            const SeatSnapshot& hero = s.seats[kHeroSeat];
            if (folded) {
                // The hand is still being played after Hero's fold.
                EXPECT_TRUE(hero.revealed_after_fold);
                ASSERT_TRUE(hero.visible_hole);
                EXPECT_EQ(*hero.visible_hole, *dealt);
                EXPECT_FALSE(s.bots_revealed);
                for (int seat = 1; seat < kMaxSeats; ++seat) {
                    EXPECT_FALSE(s.seats[seat].visible_hole.has_value()) << "seat " << seat;
                    EXPECT_FALSE(s.seats[seat].revealed_after_fold) << "seat " << seat;
                }
                ++checked;
            } else {
                EXPECT_FALSE(hero.revealed_after_fold);
            }
            if (s.phase == ControllerPhase::HeroToAct) {
                dealt = hero.visible_hole;
                if (s.legal.allows(ActionType::Fold)) {
                    ASSERT_TRUE(c.submit_hero_action({ActionType::Fold, 0}));
                    folded = true;
                } else {
                    ASSERT_TRUE(c.submit_hero_action(passive(s.legal)));
                }
            }
            c.tick(400.0);
        }
        if (c.snapshot().phase == ControllerPhase::SessionOver) {
            c.new_session();
        } else {
            ASSERT_TRUE(c.next_hand());
        }
    }
    EXPECT_GT(checked, 0);
}

TEST_F(Controller, RevealIsRefusedDuringAHandAndShowsEveryBotAfterIt) {
    fs::path log_path;
    std::vector<std::vector<std::string>> revealed_cards;
    {
        LocalGameController c(options());
        c.tick(0.0);
        for (int hand = 0; hand < 25; ++hand) {
            c.tick(0.0);
            if (c.snapshot().phase == ControllerPhase::HeroToAct) {
                EXPECT_FALSE(c.reveal_bot_hands());
                EXPECT_FALSE(c.snapshot().bots_revealed);
            }
            play_hand_out(c, [](const TableSnapshot& s) { return passive(s.legal); });

            const TableSnapshot before = c.snapshot();
            ASSERT_TRUE(c.reveal_bot_hands());
            const TableSnapshot& after = c.snapshot();
            EXPECT_TRUE(after.bots_revealed);
            expect_no_hidden_text(after);

            std::set<int> ids;
            for (const Card& card : after.board) ids.insert(card.id);
            std::vector<std::string> row(kMaxSeats);
            for (int seat = 0; seat < kMaxSeats; ++seat) {
                const SeatSnapshot& s = after.seats[seat];
                EXPECT_EQ(s.shown_hand, before.seats[seat].shown_hand);
                EXPECT_EQ(s.won, before.seats[seat].won);
                ASSERT_EQ(s.position.has_value(), s.visible_hole.has_value()) << "seat " << seat;
                EXPECT_EQ(s.revealed_after_fold, s.position && s.status == SeatStatus::Folded);
                if (s.visible_hole) {
                    EXPECT_TRUE(ids.insert((*s.visible_hole)[0].id).second);
                    EXPECT_TRUE(ids.insert((*s.visible_hole)[1].id).second);
                    row[seat] = (*s.visible_hole)[0].to_string() + (*s.visible_hole)[1].to_string();
                }
            }
            revealed_cards.push_back(std::move(row));

            if (after.phase == ControllerPhase::SessionOver) {
                c.new_session();
            } else {
                ASSERT_TRUE(c.next_hand());
            }
            EXPECT_FALSE(c.snapshot().bots_revealed);
            for (int seat = 1; seat < kMaxSeats; ++seat) {
                EXPECT_FALSE(c.snapshot().seats[seat].visible_hole.has_value());
                EXPECT_FALSE(c.snapshot().seats[seat].revealed_after_fold);
            }
        }
    }

    // Where the log records a seat's cards, they must be the ones revealed. The session
    // can restart, so hands are matched by order rather than by hand number.
    const auto lines = read_json_lines(hands());
    ASSERT_EQ(lines.size(), revealed_cards.size());
    int checked = 0;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        for (const json& seat : lines[i]["seats"]) {
            if (!seat.contains("c")) continue;
            EXPECT_EQ(seat["c"].get<std::string>(), revealed_cards[i][seat["s"].get<int>()]);
            ++checked;
        }
    }
    EXPECT_GT(checked, 0);
}

TEST_F(Controller, RevealingDoesNotChangeTheLogs) {
    const auto run = [&](const std::string& name, bool reveal) {
        ControllerOptions o = options();
        o.log_dir = dir_ / name;
        LocalGameController c(o);
        for (int hand = 0; hand < 15; ++hand) {
            play_hand_out(c, [](const TableSnapshot& s) { return passive(s.legal); });
            if (reveal) { ASSERT_TRUE(c.reveal_bot_hands()); }
            if (c.snapshot().phase == ControllerPhase::SessionOver) c.new_session();
            else ASSERT_TRUE(c.next_hand());
        }
    };
    run("plain", false);
    run("revealed", true);
    const auto plain = log_without_session_ids(dir_ / "plain" / "hand_history.jsonl");
    EXPECT_FALSE(plain.empty());
    EXPECT_EQ(plain, log_without_session_ids(dir_ / "revealed" / "hand_history.jsonl"));
}

// --- Live pots through the controller ----------------------------------------

TEST_F(Controller, PotBreakdownAlwaysAddsUpToTheTotal) {
    LocalGameController c(options(7));
    bool saw_side_pot = false;
    for (int session = 0; session < 6; ++session) {
        for (int hand = 0; hand < 80 && c.snapshot().phase != ControllerPhase::SessionOver; ++hand) {
            for (int guard = 0; guard < 500; ++guard) {
                const TableSnapshot& s = c.snapshot();
                int sum = s.pots.uncalled;
                for (const Pot& pot : s.pots.pots) sum += pot.amount;
                EXPECT_EQ(sum, s.pots.total);
                if (s.pots.pots.size() > 1) saw_side_pot = true;
                if (s.phase == ControllerPhase::HandComplete || s.phase == ControllerPhase::SessionOver) break;
                if (s.phase == ControllerPhase::HeroToAct) {
                    // Shove often, so multi-way all-ins come up.
                    const Action a = s.legal.allows(ActionType::AllIn) ? Action{ActionType::AllIn} : passive(s.legal);
                    ASSERT_TRUE(c.submit_hero_action(a));
                }
                c.tick(0.0);
            }
            if (c.snapshot().phase == ControllerPhase::HandComplete) { ASSERT_TRUE(c.next_hand()); }
        }
        c.new_session();
    }
    EXPECT_TRUE(saw_side_pot);
}

TEST_F(Controller, FinishedHandPotIsWhatWasPaidOutNotReturnedChips) {
    LocalGameController c(options());
    bool saw_refund = false;
    for (int hand = 0; hand < 40; ++hand) {
        play_hand_out(c, [](const TableSnapshot& s) { return passive(s.legal); });
        const TableSnapshot& s = c.snapshot();
        int paid = 0;
        for (const PayoutLine& line : s.payouts) paid += line.amount;
        EXPECT_EQ(s.pots.total, paid);
        EXPECT_EQ(s.pots.uncalled, 0);
        if (s.refund_text) saw_refund = true;
        if (s.phase == ControllerPhase::SessionOver) c.new_session();
        else ASSERT_TRUE(c.next_hand());
    }
    EXPECT_TRUE(saw_refund);
}

// --- Logging and session lifecycle -------------------------------------------

TEST_F(Controller, EveryFinishedHandIsLoggedWithTheSessionIdAndShifterLabel) {
    std::string id;
    {
        LocalGameController c(options());
        id = c.snapshot().session.session_id;
        for (int hand = 0; hand < 25; ++hand) {
            play_hand_out(c, [](const TableSnapshot& s) { return Action{s.legal.allows(ActionType::Check)
                                                                            ? ActionType::Check
                                                                            : ActionType::Fold}; });
            if (c.snapshot().phase == ControllerPhase::SessionOver) break;
            ASSERT_TRUE(c.next_hand());
        }
    }

    const auto lines = read_json_lines(hands());
    ASSERT_GE(lines.size(), 24u);
    bool shifter_named = false;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        EXPECT_EQ(lines[i]["session_id"], id);
        EXPECT_EQ(lines[i]["h"], static_cast<int>(i) + 1);
        for (const json& seat : lines[i]["seats"]) {
            if (seat["s"] == 5) {
                shifter_named = true;
                EXPECT_EQ(seat["p"].get<std::string>().rfind("Shift:", 0), 0u);
            }
        }
    }
    EXPECT_TRUE(shifter_named);
}

TEST_F(Controller, SummaryWrittenOnceOnDestructionWithPublicNames) {
    std::string id;
    {
        LocalGameController c(options());
        id = c.snapshot().session.session_id;
    }
    const auto lines = read_json_lines(sessions());
    ASSERT_EQ(lines.size(), 1u);
    EXPECT_EQ(lines[0]["session_id"], id);
    EXPECT_FALSE(lines[0]["done"]);
    EXPECT_EQ(lines[0]["seats"][5]["p"], "Shifter");
}

TEST_F(Controller, NewSessionWritesSummaryResetsAndGetsANewId) {
    LocalGameController c(options());
    const std::string first = c.snapshot().session.session_id;
    play_hand_out(c, [](const TableSnapshot& s) { return passive(s.legal); });

    c.new_session();
    const TableSnapshot& s = c.snapshot();
    EXPECT_NE(s.session.session_id, first);
    EXPECT_EQ(s.hand_number, 1);
    EXPECT_EQ(s.session.mistakes, 0);
    for (const SeatSnapshot& seat : s.seats) EXPECT_NE(seat.status, SeatStatus::Busted);

    const auto lines = read_json_lines(sessions());
    ASSERT_EQ(lines.size(), 1u);
    EXPECT_EQ(lines[0]["session_id"], first);
}

// Pins the default lineup's logs across two sessions, so random personalities (off by
// default) can be shown to leave the classic table byte-identical, RNG streams included:
// a New Session must not rebuild the bots. The bots draw through library-defined
// distributions, so the constant is pinned for libstdc++ only.
TEST_F(Controller, OffModeLogsUnchanged) {
    {
        LocalGameController c(options(77));
        for (int session = 0; session < 2; ++session) {
            for (int hand = 0; hand < 25; ++hand) {
                play_hand_out(c, [](const TableSnapshot& s) {
                    // Calls once per street at most, so Hero sometimes folds and sometimes plays on.
                    if (s.legal.allows(ActionType::Check)) return Action{ActionType::Check, 0};
                    const bool cheap = s.legal.call_amount * 4 <= s.big_blind * 10;
                    return Action{cheap ? ActionType::Call : ActionType::Fold, 0};
                });
                if (c.snapshot().phase == ControllerPhase::SessionOver) break;
                ASSERT_TRUE(c.next_hand());
            }
            if (session == 0) c.new_session();
        }
    }
    std::uint64_t hash = 0xCBF29CE484222325ULL;
    const auto add = [&](const std::string& text) {
        for (const char ch : text) {
            hash ^= static_cast<unsigned char>(ch);
            hash *= 0x100000001B3ULL;
        }
    };
    std::size_t lines = 0;
    for (const std::string& line : log_without_session_ids(hands())) {
        add(line);
        ++lines;
    }
    for (json line : read_json_lines(sessions())) {
        line.erase("session_id");
        line.erase("ts");
        add(line.dump());
    }
    EXPECT_GE(lines, 30u);
#if defined(__GLIBCXX__)
    // Re-pinned for the bot changes listed at Golden.ClassicBotsDecideAsBefore, not for
    // any change to the log format.
    EXPECT_EQ(hash, 0x6dfd0348f7f1bb93ULL) << std::hex << "hash 0x" << hash;
#else
    GTEST_SKIP() << std::hex << "no pinned value for this standard library; hash 0x" << hash;
#endif
}

TEST_F(Controller, MistakesAreRecordedFromThePreActionViewAndLogged) {
    {
        LocalGameController c(options(3));
        int mistakes = 0;
        for (int hand = 0; hand < 40 && mistakes == 0; ++hand) {
            play_hand_out(c, [](const TableSnapshot&) { return Action{ActionType::Fold}; });
            mistakes = c.snapshot().session.mistakes;
            if (c.snapshot().phase == ControllerPhase::SessionOver) break;
            if (mistakes == 0) { ASSERT_TRUE(c.next_hand()); }
        }
        ASSERT_GT(mistakes, 0) << "always folding never gave up EV";
        ASSERT_FALSE(c.snapshot().hand_mistakes.empty());
        EXPECT_FALSE(c.snapshot().hand_mistakes[0].recommended.empty());
        EXPECT_GT(c.snapshot().session.ev_lost, 0.0);
    }

    const auto lines = read_json_lines(hands());
    const json& mistake = lines.back()["hero_mistakes"][0];
    EXPECT_EQ(mistake["did"], "F");
    EXPECT_FALSE(mistake["why"].get<std::string>().empty());
    EXPECT_FALSE(mistake["rec"].get<std::string>().empty());

    const auto summary = read_json_lines(sessions());
    ASSERT_EQ(summary.size(), 1u);
    EXPECT_GT(summary[0]["hero"]["mistakes"].get<int>(), 0);
}

TEST_F(Controller, MistakeFromAnAbandonedHandDoesNotReachTheNextSession) {
    LocalGameController c(options(3));
    // Hero folds every hand until a fold is flagged with bots still left to act, so
    // the hand is unfinished and its mistake has not been written anywhere.
    bool noted = false;
    for (int hand = 0; hand < 200 && !noted; ++hand) {
        c.tick(0.0);
        if (c.snapshot().phase == ControllerPhase::HeroToAct) {
            ASSERT_TRUE(c.submit_hero_action({ActionType::Fold}));
            noted = !c.snapshot().hand_mistakes.empty() && c.snapshot().phase == ControllerPhase::BotToAct;
            c.set_instant_play(!noted);
        }
        if (noted) break;
        c.tick(0.0);
        ASSERT_TRUE(c.next_hand());
    }
    ASSERT_TRUE(noted) << "never reached an unfinished hand with a mistake";
    const std::string abandoned = c.snapshot().session.session_id;

    c.new_session();
    c.set_instant_play(true);
    EXPECT_TRUE(c.snapshot().hand_mistakes.empty());
    EXPECT_EQ(c.snapshot().session.mistakes, 0);

    // Passive play with Hero not folding cannot flag a free fold; the first hand's line
    // must carry none of the abandoned hand's mistakes unless it earned its own.
    play_hand_out(c, [](const TableSnapshot& s) { return s.hint->action; });
    const auto lines = read_json_lines(hands());
    EXPECT_NE(lines.back()["session_id"], abandoned);
    EXPECT_EQ(lines.back()["h"], 1);
    EXPECT_TRUE(lines.back()["hero_mistakes"].empty()) << lines.back().dump();
}

TEST_F(Controller, FreezeoutEndsWhenHeroBustsAndNextHandIsRefused) {
    LocalGameController c(options(11));
    for (int session = 0; session < 30; ++session) {
        for (int hand = 0; hand < 200 && c.snapshot().phase != ControllerPhase::SessionOver; ++hand) {
            play_hand_out(c, [](const TableSnapshot& s) {
                return Action{s.legal.allows(ActionType::AllIn) ? ActionType::AllIn : ActionType::Call};
            });
            if (c.snapshot().phase == ControllerPhase::HandComplete) { ASSERT_TRUE(c.next_hand()); }
        }
        const TableSnapshot& s = c.snapshot();
        if (s.phase == ControllerPhase::SessionOver && s.session.hero_busted) {
            EXPECT_FALSE(c.next_hand());
            EXPECT_EQ(s.session.hero_net, -2000);
            EXPECT_EQ(s.seats[kHeroSeat].status, SeatStatus::Busted);
            c.tick(1000.0);
            EXPECT_EQ(c.snapshot().phase, ControllerPhase::SessionOver);
            const auto summaries = read_json_lines(sessions());
            ASSERT_FALSE(summaries.empty());
            EXPECT_TRUE(summaries.back()["done"]);
            EXPECT_TRUE(summaries.back()["hero"]["bust"]);
            c.new_session();
            EXPECT_EQ(c.snapshot().seats[kHeroSeat].stack + c.snapshot().seats[kHeroSeat].street_bet, 2000);
            return;
        }
        c.new_session();
    }
    FAIL() << "Hero never busted while shoving every hand";
}

TEST_F(Controller, UnwritableLogDirectoryIsReportedButPlayContinues) {
    fs::create_directories(dir_);
    std::ofstream(dir_ / "blocked").put('x');
    ControllerOptions o = options();
    o.log_dir = dir_ / "blocked";  // A file, so nothing can be created inside it

    LocalGameController c(o);
    EXPECT_TRUE(c.snapshot().log_error.has_value());
    play_hand_out(c, [](const TableSnapshot& s) { return passive(s.legal); });
    EXPECT_NE(c.snapshot().phase, ControllerPhase::BotToAct);
}

TEST_F(Controller, LoggingRecoversOnceTheFolderCanBeUsed) {
    fs::create_directories(dir_);
    std::ofstream(dir_ / "blocked").put('x');
    ControllerOptions o = options();
    o.log_dir = dir_ / "blocked";
    LocalGameController c(o);
    const auto fold_out = [&] { play_hand_out(c, [](const TableSnapshot& s) { return passive(s.legal); }); };
    fold_out();
    ASSERT_TRUE(c.snapshot().log_error.has_value());

    fs::remove(dir_ / "blocked");  // The next hand can open its log
    ASSERT_EQ(c.snapshot().phase, ControllerPhase::HandComplete);
    ASSERT_TRUE(c.next_hand());
    fold_out();
    EXPECT_FALSE(c.snapshot().log_error.has_value());
    EXPECT_EQ(read_json_lines(o.log_dir / "hand_history.jsonl").size(), 1u);
}

TEST_F(Controller, SessionLogErrorStaysUntilItsOwnFileRecovers) {
    ControllerOptions o = options();
    const fs::path blocked = o.log_dir / "session_summary.jsonl";
    fs::create_directories(blocked);  // A folder where the file should be; the hand log is fine
    LocalGameController c(o);
    const auto fold_out = [&] { play_hand_out(c, [](const TableSnapshot& s) { return passive(s.legal); }); };
    ASSERT_TRUE(c.snapshot().log_error.has_value());
    fold_out();
    EXPECT_EQ(read_json_lines(o.log_dir / "hand_history.jsonl").size(), 1u);
    EXPECT_TRUE(c.snapshot().log_error.has_value());  // The hand was written; the session still can't be

    fs::remove(blocked);
    ASSERT_EQ(c.snapshot().phase, ControllerPhase::HandComplete);
    ASSERT_TRUE(c.next_hand());
    fold_out();
    EXPECT_FALSE(c.snapshot().log_error.has_value());
    c.new_session();
    EXPECT_EQ(read_json_lines(blocked).size(), 1u);
}

TEST_F(Controller, SkipToHandEndNeedsAFoldAndKeepsTheHandTheSame) {
    // Two controllers on one seed: one watches the bots, the other skips.
    ControllerOptions a = options();
    a.seed = 31;
    a.bot_delay_ms = 1.0;
    a.instant_play = false;
    ControllerOptions b = a;
    b.log_dir = dir_ / "skip";
    LocalGameController watched(a);
    LocalGameController skipped(b);
    int skips = 0;
    for (int hand = 0; hand < 25; ++hand) {
        for (LocalGameController* c : {&watched, &skipped}) {
            while (c->snapshot().phase == ControllerPhase::BotToAct || c->snapshot().phase == ControllerPhase::HeroToAct) {
                if (c->snapshot().phase == ControllerPhase::HeroToAct) {
                    EXPECT_FALSE(c->skip_to_hand_end());
                    const bool fold = c->snapshot().legal.allows(ActionType::Fold) && !c->snapshot().legal.allows(ActionType::Check);
                    ASSERT_TRUE(c->submit_hero_action({fold ? ActionType::Fold : ActionType::Check}));
                } else if (c == &skipped && c->snapshot().can_skip_to_end) {
                    EXPECT_TRUE(c->skip_to_hand_end());
                    EXPECT_NE(c->snapshot().phase, ControllerPhase::BotToAct);
                    ++skips;
                } else {
                    EXPECT_EQ(c->snapshot().can_skip_to_end, c->snapshot().seats[kHeroSeat].status == SeatStatus::Folded);
                    c->tick(5.0);
                }
            }
        }
        ASSERT_EQ(watched.snapshot().action_log, skipped.snapshot().action_log);
        if (watched.snapshot().phase != ControllerPhase::HandComplete) break;
        ASSERT_TRUE(watched.next_hand());
        ASSERT_TRUE(skipped.next_hand());
    }
    EXPECT_GT(skips, 5);
}

TEST_F(Controller, ReviewsEveryDecisionAndCountsThem) {
    LocalGameController c(options());
    int decisions = 0;
    int as_advised = 0;
    for (int hand = 0; hand < 12 && c.snapshot().phase != ControllerPhase::SessionOver; ++hand) {
        int in_hand = 0;
        while (c.snapshot().phase == ControllerPhase::BotToAct || c.snapshot().phase == ControllerPhase::HeroToAct) {
            if (c.snapshot().phase == ControllerPhase::BotToAct) {
                c.tick(1000.0);
                continue;
            }
            EXPECT_EQ(c.snapshot().hand_reviews.size(), static_cast<std::size_t>(in_hand));
            // Follow the advice on even hands; call or check everything on odd ones.
            const Action action = hand % 2 == 0 ? c.snapshot().hint->action : passive(c.snapshot().legal);
            const std::string advice = c.snapshot().hint->best_action;
            const std::string why = c.snapshot().hint->rationale;
            ASSERT_TRUE(c.submit_hero_action(action));
            ++in_hand;
            ++decisions;
            ASSERT_EQ(c.snapshot().hand_reviews.size(), static_cast<std::size_t>(in_hand));
            const DecisionReview& review = c.snapshot().hand_reviews.back();
            EXPECT_EQ(review.recommended, advice);
            EXPECT_EQ(review.rationale, why);
            if (hand % 2 == 0) {
                EXPECT_TRUE(review.same_kind);
                EXPECT_FALSE(review.mistake);
            }
            as_advised += review.same_kind && !review.mistake ? 1 : 0;
        }
        std::size_t flagged = 0;
        for (const DecisionReview& review : c.snapshot().hand_reviews) flagged += review.mistake ? 1u : 0u;
        EXPECT_EQ(flagged, c.snapshot().hand_mistakes.size());
        EXPECT_EQ(c.snapshot().session.decisions, decisions);
        EXPECT_EQ(c.snapshot().session.decisions_as_advised, as_advised);
        if (c.snapshot().phase == ControllerPhase::HandComplete) {
            ASSERT_TRUE(c.next_hand());
            EXPECT_TRUE(c.snapshot().hand_reviews.empty() || c.snapshot().phase == ControllerPhase::HeroToAct);
        }
    }
    EXPECT_GT(decisions, 5);
    c.new_session();
    EXPECT_EQ(c.snapshot().session.decisions, 0);
}

TEST_F(Controller, SeatsShowTheirLatestActionOnTheStreet) {
    ControllerOptions o = options();
    o.instant_play = false;
    o.bot_delay_ms = 1.0;
    LocalGameController c(o);
    int seen = 0;
    for (int step = 0; step < 400 && c.snapshot().phase != ControllerPhase::SessionOver; ++step) {
        const TableSnapshot& s = c.snapshot();
        for (const SeatSnapshot& seat : s.seats) {
            if (!seat.last_action) continue;
            ++seen;
            EXPECT_EQ(s.phase == ControllerPhase::BotToAct || s.phase == ControllerPhase::HeroToAct, true);
            // A bet, call or raise names no more than the chips in front of the seat.
            const std::size_t digits = seat.last_action->find_first_of("0123456789");
            if (digits != std::string::npos) {
                EXPECT_LE(std::stoi(seat.last_action->substr(digits)), seat.street_bet);
            }
        }
        if (s.phase == ControllerPhase::HeroToAct) {
            ASSERT_TRUE(c.submit_hero_action(passive(s.legal)));
        } else if (s.phase == ControllerPhase::HandComplete) {
            for (const SeatSnapshot& seat : s.seats) EXPECT_FALSE(seat.last_action.has_value());
            ASSERT_TRUE(c.next_hand());
        } else {
            c.tick(5.0);
        }
    }
    EXPECT_GT(seen, 50);
}

// --- Solver mode -------------------------------------------------------------------

namespace {

bool contests(SeatStatus status) { return status == SeatStatus::Active || status == SeatStatus::AllIn; }

int contesting(const TableSnapshot& s) {
    int count = 0;
    for (const SeatSnapshot& seat : s.seats) count += contests(seat.status) ? 1 : 0;
    return count;
}

// Hero to act postflop heads-up against an opponent with chips behind: what the
// solver handles.
bool solvable(const TableSnapshot& s) {
    if (s.phase != ControllerPhase::HeroToAct || s.street == Street::Preflop || contesting(s) != 2) return false;
    for (int seat = 1; seat < kMaxSeats; ++seat) {
        if (s.seats[static_cast<std::size_t>(seat)].status == SeatStatus::AllIn) return false;
    }
    return true;
}

// Ticks until the solve for the current decision leaves Running, or the time is up.
const SolverProgress& wait_for_solver(IGameController& c, double timeout_ms) {
    const auto start = std::chrono::steady_clock::now();
    while (c.snapshot().solver.progress.state == SolverState::Running &&
           std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() < timeout_ms) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        c.tick(0.0);
    }
    return c.snapshot().solver.progress;
}

bool legal_for(const LegalActions& legal, const Action& action) {
    if (!legal.allows(action.type)) return false;
    if (action.type == ActionType::Bet || action.type == ActionType::Raise) {
        return action.amount >= legal.min_raise_to && action.amount <= legal.max_raise_to;
    }
    return true;
}

// Plays hands with Hero passive until `stop` returns true at a Hero decision; then
// returns with that decision pending. Fails after `hands` hands.
template <typename Stop>
bool play_until(LocalGameController& c, int hands, Stop stop) {
    for (int hand = 0; hand < hands; ++hand) {
        c.tick(0.0);
        for (int guard = 0; guard < 500; ++guard) {
            const TableSnapshot& s = c.snapshot();
            if (s.phase == ControllerPhase::HandComplete || s.phase == ControllerPhase::SessionOver) break;
            if (s.phase == ControllerPhase::HeroToAct) {
                if (stop(s)) return true;
                if (!c.submit_hero_action(passive(s.legal))) return false;
            }
            c.tick(1e9);
        }
        if (c.snapshot().phase == ControllerPhase::SessionOver) {
            c.new_session();
        } else if (!c.next_hand()) {
            return false;
        }
    }
    return false;
}

}  // namespace

TEST_F(Controller, SolverModeHeadsUpRiverProducesAdvice) {
    ControllerOptions o = options();
    o.solver_enabled = true;
    o.solver_tier_override = SolverTier::River;
    o.solver_fixed_iterations = 200;
    LocalGameController c(o);
    EXPECT_TRUE(c.solver_enabled());
    EXPECT_TRUE(c.snapshot().solver.available);
    EXPECT_EQ(c.snapshot().solver.tier, SolverTier::River);
    EXPECT_NE(c.snapshot().solver.hardware_summary.find("(tier set to River)"), std::string::npos);

    ASSERT_TRUE(play_until(c, 200, [](const TableSnapshot& s) { return solvable(s) && s.street == Street::River; }));
    const SolverProgress progress = wait_for_solver(c, 10'000);
    ASSERT_EQ(progress.state, SolverState::Done) << progress.note;
    EXPECT_EQ(progress.iterations, 200);
    ASSERT_TRUE(progress.advice);
    ASSERT_TRUE(progress.exploitability_pct);
    EXPECT_EQ(progress.advice->street_label, "River");
    const TableSnapshot& s = c.snapshot();
    double total = 0.0;
    for (const SolverOption& option : progress.advice->options) {
        EXPECT_TRUE(legal_for(s.legal, option.action)) << option.label;
        EXPECT_GE(option.freq, 0.0);
        total += option.freq;
    }
    EXPECT_NEAR(total, 1.0, 1e-3);
    EXPECT_TRUE(s.hint.has_value());  // The heuristic hint is still there
    ASSERT_TRUE(c.submit_hero_action(progress.advice->best));
    EXPECT_EQ(c.snapshot().solver.progress.state, SolverState::Off);
}

TEST_F(Controller, SolverModeMultiwayFallsBack) {
    ControllerOptions o = options();
    o.solver_enabled = true;
    o.solver_tier_override = SolverTier::Turn;
    LocalGameController c(o);
    ASSERT_TRUE(play_until(c, 200, [](const TableSnapshot& s) {
        return s.phase == ControllerPhase::HeroToAct && s.street != Street::Preflop && contesting(s) > 2;
    }));
    const SolverProgress progress = wait_for_solver(c, 10'000);
    EXPECT_EQ(progress.state, SolverState::NotApplicable);
    EXPECT_NE(progress.note.find("(multiway)"), std::string::npos) << progress.note;
    EXPECT_FALSE(progress.advice);
    EXPECT_TRUE(c.snapshot().hint.has_value());
}

// Solver mode only adds advice: the same seeded session logs the same hands and the
// same mistakes with it on, while solves run (and are cancelled) beside the play.
TEST_F(Controller, SolverDoesNotChangeMistakesOrLogs) {
    const auto run = [&](const std::string& name, bool solver) {
        ControllerOptions o = options(11);
        o.log_dir = dir_ / name;
        o.solver_enabled = solver;
        o.solver_tier_override = SolverTier::Turn;
        o.solver_budget_ms = 2000;
        o.solver_threads = 2;
        LocalGameController c(o);
        int solved = 0;
        for (int hand = 0; hand < 25; ++hand) {
            play_hand_out(c, [&](const TableSnapshot& s) {
                if (solver && solvable(s)) {
                    // Let the solve start, so it is running when Hero acts.
                    for (int i = 0; i < 5; ++i) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                        c.tick(0.0);
                    }
                    ++solved;
                }
                return passive(s.legal);
            });
            if (c.snapshot().phase == ControllerPhase::SessionOver) c.new_session();
            else EXPECT_TRUE(c.next_hand());
        }
        return std::pair{c.snapshot().session, solved};
    };
    const auto [off, unused] = run("off", false);
    const auto [on, solved] = run("on", true);
    EXPECT_GT(solved, 0);
    EXPECT_EQ(off.mistakes, on.mistakes);
    EXPECT_EQ(off.ev_lost, on.ev_lost);
    EXPECT_EQ(off.hands_played, on.hands_played);
    const auto plain = log_without_session_ids(dir_ / "off" / "hand_history.jsonl");
    EXPECT_FALSE(plain.empty());
    EXPECT_EQ(plain, log_without_session_ids(dir_ / "on" / "hand_history.jsonl"));
}

TEST_F(Controller, SolverIsCancelledWhenHeroActs) {
    ControllerOptions o = options();
    o.instant_play = false;
    o.bot_delay_ms = 1e6;  // Bots act only when the test says so
    o.solver_tier_override = SolverTier::Turn;
    o.solver_budget_ms = 60'000;
    o.solver_threads = 2;
    LocalGameController c(o);
    EXPECT_FALSE(c.solver_enabled());
    EXPECT_EQ(c.solver_budget_ms(), 60'000);
    ASSERT_TRUE(play_until(c, 200, [](const TableSnapshot& s) { return solvable(s) && s.street != Street::River; }));
    EXPECT_EQ(c.snapshot().solver.progress.state, SolverState::Off);  // The mode is off

    // Turning it on solves the decision already pending.
    c.set_solver_enabled(true);
    EXPECT_EQ(c.snapshot().solver.progress.state, SolverState::Running);
    const auto start = std::chrono::steady_clock::now();
    while (c.snapshot().solver.progress.iterations == 0 && c.snapshot().solver.progress.state == SolverState::Running &&
           std::chrono::steady_clock::now() - start < std::chrono::seconds(30)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        c.tick(0.0);
    }
    ASSERT_EQ(c.snapshot().solver.progress.state, SolverState::Running) << c.snapshot().solver.progress.note;
    const std::string street_label = c.snapshot().solver.progress.note;
    EXPECT_TRUE(street_label == "Turn" || street_label == "Flop (approximate: no river betting)") << street_label;

    // Acting clears the panel at once, and nothing from the old solve comes back.
    ASSERT_TRUE(c.submit_hero_action(passive(c.snapshot().legal)));
    EXPECT_EQ(c.snapshot().solver.progress.state, SolverState::Off);
    for (int i = 0; i < 20; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        c.tick(0.0);
        EXPECT_EQ(c.snapshot().solver.progress.state, SolverState::Off);
    }
    c.set_solver_budget_ms(3000);
    EXPECT_EQ(c.solver_budget_ms(), 3000);
    c.set_solver_enabled(false);
    EXPECT_FALSE(c.solver_enabled());
}

// --- Random personalities -----------------------------------------------------

namespace {

std::vector<std::string> style_names() {
    std::vector<std::string> styles;
    for (const BotKind kind : kRandomPoolKinds) styles.emplace_back(bot_kind_name(kind));
    return styles;
}

bool is_pool_name(const std::string& name) {
    for (const std::string_view candidate : bot_name_pool()) {
        if (candidate == name) return true;
    }
    return false;
}

// No style, and no Shift: or Tilt: label, anywhere the table shows text.
void expect_no_styles(const TableSnapshot& s) {
    std::vector<std::string> texts;
    for (const SeatSnapshot& seat : s.seats) {
        texts.push_back(seat.name);
        EXPECT_FALSE(seat.style.has_value()) << *seat.style;
    }
    for (const std::string& line : s.action_log) texts.push_back(line);
    for (const PayoutLine& line : s.payouts) texts.push_back(line.name);
    if (s.waiting_on) texts.push_back(*s.waiting_on);
    if (s.refund_text) texts.push_back(*s.refund_text);
    if (s.session.winner) texts.push_back(*s.session.winner);
    std::vector<std::string> hidden = style_names();
    hidden.emplace_back("Shift:");
    hidden.emplace_back("Tilt:");
    for (const std::string& text : texts) {
        for (const std::string& style : hidden) EXPECT_EQ(text.find(style), std::string::npos) << text;
    }
}

Action shove(const TableSnapshot& s) {
    if (s.legal.allows(ActionType::AllIn)) return {ActionType::AllIn, 0};
    return passive(s.legal);
}

// The style part of a "Name:Style" label.
std::string style_of(const std::string& label) { return label.substr(label.find(':') + 1); }

}  // namespace

TEST_F(Controller, RandomLineupKeepsHeroAndDrawsFiveDistinctNamesAndStyles) {
    ControllerOptions o = options(5);
    o.random_personalities = true;
    std::array<std::string, kMaxSeats> names;
    {
        LocalGameController c(o);
        const TableSnapshot& s = c.snapshot();
        EXPECT_TRUE(s.random_personalities);
        EXPECT_TRUE(s.random_lineup_active);
        EXPECT_EQ(s.seats[kHeroSeat].name, "Hero");
        std::set<std::string> distinct;
        names[kHeroSeat] = "Hero";
        for (int seat = 1; seat < kMaxSeats; ++seat) {
            names[static_cast<std::size_t>(seat)] = s.seats[static_cast<std::size_t>(seat)].name;
            EXPECT_TRUE(is_pool_name(s.seats[static_cast<std::size_t>(seat)].name));
            distinct.insert(s.seats[static_cast<std::size_t>(seat)].name);
        }
        EXPECT_EQ(distinct.size(), 5u);
        EXPECT_TRUE(s.session.lineup.empty());  // Not before the session is over

        // The same seed draws the same table.
        LocalGameController again(o);
        for (int seat = 0; seat < kMaxSeats; ++seat) {
            EXPECT_EQ(again.snapshot().seats[static_cast<std::size_t>(seat)].name, names[static_cast<std::size_t>(seat)]);
        }
    }
    // The summaries name each bot with its style, five distinct styles.
    const auto lines = read_json_lines(sessions());
    ASSERT_EQ(lines.size(), 2u);
    std::set<std::string> styles;
    for (const json& seat : lines[0]["seats"]) {
        const std::string label = seat["p"];
        const int index = seat["s"];
        if (index == kHeroSeat) {
            EXPECT_EQ(label, "Hero");
            continue;
        }
        EXPECT_EQ(label.rfind(names[static_cast<std::size_t>(index)] + ":", 0), 0u) << label;
        const std::vector<std::string> all = style_names();
        EXPECT_NE(std::find(all.begin(), all.end(), style_of(label)), all.end()) << label;
        styles.insert(style_of(label));
    }
    EXPECT_EQ(styles.size(), 5u);
    EXPECT_EQ(lines[0]["seats"], lines[1]["seats"]);
}

TEST_F(Controller, RandomLineupsCoverEveryStyleInEveryPlace) {
    ControllerOptions o = options(6);
    o.random_personalities = true;
    {
        LocalGameController c(o);
        for (int session = 0; session < 80; ++session) c.new_session();
    }
    std::map<std::string, std::set<int>> places;
    std::set<std::string> lineups;
    for (const json& line : read_json_lines(sessions())) {
        std::string lineup;
        for (const json& seat : line["seats"]) {
            if (seat["s"] == kHeroSeat) continue;
            places[style_of(seat["p"])].insert(seat["s"].get<int>());
            lineup += seat["p"].get<std::string>() + " ";
        }
        lineups.insert(lineup);
    }
    EXPECT_EQ(places.size(), kRandomPoolKinds.size());
    for (const auto& [style, seats] : places) EXPECT_EQ(seats.size(), 5u) << style;
    EXPECT_GT(lineups.size(), 70u);  // Sessions really draw new tables
}

// Show styles puts each bot's public style on its seat, matching the end-of-session
// lineup, and changes nothing else: the same seed plays and logs the same hands.
TEST_F(Controller, ShowStylesPutsThePublicStyleOnEachSeatAndLeavesPlayAlone) {
    ControllerOptions plain = options(8);
    plain.random_personalities = true;
    plain.log_dir = dir_ / "plain";
    ControllerOptions shown = plain;
    shown.log_dir = dir_ / "shown";

    const auto play = [](LocalGameController& c, bool check_styles) {
        bool over = false;
        for (int hand = 0; hand < 400 && !over; ++hand) {
            c.tick(0.0);
            for (int guard = 0; guard < 500; ++guard) {
                const TableSnapshot& s = c.snapshot();
                if (check_styles) {
                    EXPECT_TRUE(s.show_bot_styles);
                    EXPECT_FALSE(s.seats[kHeroSeat].style.has_value());
                    for (int seat = 1; seat < kMaxSeats; ++seat) {
                        const std::optional<std::string>& style = s.seats[static_cast<std::size_t>(seat)].style;
                        ASSERT_TRUE(style.has_value());
                        const std::vector<std::string> all = style_names();
                        EXPECT_NE(std::find(all.begin(), all.end(), *style), all.end()) << *style;
                        EXPECT_EQ(style->find(':'), std::string::npos) << *style;  // Never Shift: or Tilt:
                    }
                } else {
                    expect_no_styles(s);
                }
                if (s.phase == ControllerPhase::HandComplete || s.phase == ControllerPhase::SessionOver) break;
                if (s.phase == ControllerPhase::HeroToAct) {
                    ASSERT_TRUE(c.submit_hero_action(shove(s)));
                }
                c.tick(0.0);
            }
            const TableSnapshot& s = c.snapshot();
            if (s.phase == ControllerPhase::SessionOver) {
                over = true;
                if (check_styles) {
                    ASSERT_EQ(s.session.lineup.size(), 5u);
                    for (int seat = 1; seat < kMaxSeats; ++seat) {
                        const SeatSnapshot& out = s.seats[static_cast<std::size_t>(seat)];
                        EXPECT_EQ(s.session.lineup[static_cast<std::size_t>(seat - 1)], out.name + ": " + *out.style);
                    }
                }
            } else {
                ASSERT_TRUE(c.next_hand());
            }
        }
        EXPECT_TRUE(over);
    };
    {
        LocalGameController a(plain);
        play(a, false);
        LocalGameController b(shown);
        EXPECT_FALSE(b.show_bot_styles());
        b.set_show_bot_styles(true);
        play(b, true);
        b.new_session();  // The option lasts across sessions
        EXPECT_TRUE(b.snapshot().seats[1].style.has_value());
    }
    const auto plain_log = log_without_session_ids(plain.log_dir / "hand_history.jsonl");
    ASSERT_FALSE(plain_log.empty());
    const auto shown_log = log_without_session_ids(shown.log_dir / "hand_history.jsonl");
    ASSERT_GE(shown_log.size(), plain_log.size());
    EXPECT_EQ(plain_log, std::vector<std::string>(shown_log.begin(), shown_log.begin() + static_cast<std::ptrdiff_t>(plain_log.size())));
}

// The classic table has no styles to show: its names already are its styles.
TEST_F(Controller, ShowStylesDoesNothingForTheClassicTable) {
    LocalGameController c(options(3));
    c.set_show_bot_styles(true);
    EXPECT_TRUE(c.snapshot().show_bot_styles);
    for (const SeatSnapshot& seat : c.snapshot().seats) EXPECT_FALSE(seat.style.has_value());
}

TEST_F(Controller, RandomStylesStayHiddenUntilTheSessionEndsAndAreLogged) {
    ControllerOptions o = options(8);
    o.random_personalities = true;
    int finished_sessions = 0;
    {
        LocalGameController c(o);
        for (int hand = 0; hand < 400 && finished_sessions < 3; ++hand) {
            c.tick(0.0);
            for (int guard = 0; guard < 500; ++guard) {
                const TableSnapshot& s = c.snapshot();
                expect_no_styles(s);
                if (s.phase == ControllerPhase::HandComplete || s.phase == ControllerPhase::SessionOver) break;
                EXPECT_TRUE(s.session.lineup.empty());
                if (s.phase == ControllerPhase::HeroToAct) {
                    ASSERT_TRUE(c.submit_hero_action(shove(s)));
                }
                c.tick(0.0);
            }
            const TableSnapshot& s = c.snapshot();
            if (s.phase == ControllerPhase::SessionOver) {
                ++finished_sessions;
                ASSERT_EQ(s.session.lineup.size(), 5u);
                for (int seat = 1; seat < kMaxSeats; ++seat) {
                    const std::string& entry = s.session.lineup[static_cast<std::size_t>(seat - 1)];
                    EXPECT_EQ(entry.rfind(s.seats[static_cast<std::size_t>(seat)].name + ": ", 0), 0u) << entry;
                    EXPECT_EQ(entry.find("Shift:"), std::string::npos);
                    EXPECT_EQ(entry.find("Tilt:"), std::string::npos);
                }
                c.new_session();
                EXPECT_TRUE(c.snapshot().session.lineup.empty());
            } else {
                EXPECT_TRUE(s.session.lineup.empty());
                ASSERT_TRUE(c.next_hand());
            }
        }
    }
    EXPECT_GT(finished_sessions, 0);

    // Every bot's hand-log label is its name and the style it played that hand.
    const std::vector<std::string> styles = style_names();
    const auto valid_style = [&](const std::string& style) {
        if (style.rfind("Shift:", 0) == 0) {
            const std::string sub = style.substr(6);
            return sub == "Nit" || sub == "Loose" || sub == "GTO" || sub == "WildGTO";
        }
        if (style == "Tilt:On" || style == "Tilt:Off") return true;
        return std::find(styles.begin(), styles.end(), style) != styles.end() && style != "Shifter" && style != "Tilter";
    };
    int checked = 0;
    for (const json& line : read_json_lines(hands())) {
        for (const json& seat : line["seats"]) {
            const std::string label = seat["p"];
            if (seat["s"] == kHeroSeat) {
                EXPECT_EQ(label, "Hero");
                continue;
            }
            const std::size_t colon = label.find(':');
            ASSERT_NE(colon, std::string::npos) << label;
            EXPECT_TRUE(is_pool_name(label.substr(0, colon))) << label;
            EXPECT_TRUE(valid_style(label.substr(colon + 1))) << label;
            ++checked;
        }
    }
    EXPECT_GT(checked, 0);
}

TEST_F(Controller, TheOptionWaitsForTheNextSessionAndTurningItOffRestoresTheClassicTable) {
    LocalGameController c(options());
    const std::array<std::string, kMaxSeats> classic{"Hero", "Nit", "Loose", "GTO", "WildGTO", "Shifter"};
    const auto names = [&] {
        std::array<std::string, kMaxSeats> out;
        for (int seat = 0; seat < kMaxSeats; ++seat) {
            out[static_cast<std::size_t>(seat)] = c.snapshot().seats[static_cast<std::size_t>(seat)].name;
        }
        return out;
    };
    EXPECT_EQ(names(), classic);
    EXPECT_FALSE(c.random_personalities());

    c.set_random_personalities(true);
    EXPECT_TRUE(c.random_personalities());
    EXPECT_TRUE(c.snapshot().random_personalities);
    EXPECT_FALSE(c.snapshot().random_lineup_active);
    EXPECT_EQ(names(), classic);  // Not until the next session

    c.new_session();
    EXPECT_TRUE(c.snapshot().random_lineup_active);
    for (int seat = 1; seat < kMaxSeats; ++seat) EXPECT_TRUE(is_pool_name(names()[static_cast<std::size_t>(seat)]));

    c.set_random_personalities(false);
    EXPECT_TRUE(c.snapshot().random_lineup_active);  // Still this session's table
    c.new_session();
    EXPECT_FALSE(c.snapshot().random_lineup_active);
    EXPECT_EQ(names(), classic);

    c.new_session();  // Off to off keeps the classic bots
    EXPECT_EQ(names(), classic);
}

// --- Game setup: freezeout sizes and tournaments --------------------------------

namespace {

Action check_or_fold(const TableSnapshot& s) {
    return {s.legal.allows(ActionType::Check) ? ActionType::Check : ActionType::Fold};
}

GameSetup fast_tournament(LevelUnit unit, int length, AnteType antes = AnteType::BigBlind) {
    GameSetup setup = default_tournament();
    setup.unit = unit;
    setup.level_length = length;
    setup.ante_type = antes;
    setup.ante_from_level = 2;
    return setup;
}

}  // namespace

TEST_F(Controller, FreezeoutUsesTheChosenBlindAndStack) {
    ControllerOptions o = options();
    o.setup.big_blind = 50;
    o.setup.starting_bb = 40;
    {
        LocalGameController c(o);
        const TableSnapshot& s = c.snapshot();
        EXPECT_EQ(s.mode, GameMode::Freezeout);
        EXPECT_FALSE(s.tournament);
        EXPECT_EQ(s.small_blind, 25);
        EXPECT_EQ(s.big_blind, 50);
        int chips = 0;
        for (const SeatSnapshot& seat : s.seats) chips += seat.stack + seat.street_bet;
        EXPECT_EQ(chips, 6 * 2000);
        play_hand_out(c, check_or_fold);
    }
    const auto lines = read_json_lines(hands());
    ASSERT_FALSE(lines.empty());
    EXPECT_EQ(lines[0]["sb"], 25);
    EXPECT_EQ(lines[0]["bb"], 50);
    EXPECT_FALSE(lines[0].contains("lvl"));
    EXPECT_FALSE(lines[0].contains("ante"));
    const auto summary = read_json_lines(sessions());
    ASSERT_EQ(summary.size(), 1u);
    EXPECT_FALSE(summary[0].contains("mode"));
    EXPECT_EQ(summary[0]["bb"], 50);
}

TEST_F(Controller, AnInvalidSetupIsRefused) {
    ControllerOptions o = options();
    o.setup.big_blind = 1;
    EXPECT_THROW(LocalGameController{o}, std::invalid_argument);

    LocalGameController c(options());
    GameSetup bad = default_tournament();
    bad.level_length = 0;
    EXPECT_FALSE(c.set_game_setup(bad));
    EXPECT_EQ(c.game_setup(), default_freezeout());
}

TEST_F(Controller, TheSetupWaitsForTheNextSession) {
    LocalGameController c(options());
    ASSERT_TRUE(c.set_game_setup(default_tournament()));
    EXPECT_EQ(c.snapshot().mode, GameMode::Freezeout);
    EXPECT_EQ(c.game_setup().mode, GameMode::Tournament);

    c.new_session();
    const TableSnapshot& s = c.snapshot();
    EXPECT_EQ(s.mode, GameMode::Tournament);
    ASSERT_TRUE(s.tournament);
    EXPECT_EQ(s.tournament->level, 1);
    EXPECT_EQ(s.tournament->next->big_blind, 30);
    int chips = 0;
    for (const SeatSnapshot& seat : s.seats) chips += seat.stack + seat.street_bet;
    EXPECT_EQ(chips, 6 * 1000);  // 50 BB of 20
}

TEST_F(Controller, ANewSetupDoesNotReplayTheLastSessionsCards) {
    const auto first_hero_cards = [&](bool change_setup) {
        LocalGameController c(options(9));
        const auto session_one = c.snapshot().seats[kHeroSeat].visible_hole;
        if (change_setup) {
            EXPECT_TRUE(c.set_game_setup(default_tournament()));
        }
        c.new_session();
        return std::pair{session_one, c.snapshot().seats[kHeroSeat].visible_hole};
    };
    const auto same = first_hero_cards(false);
    const auto changed = first_hero_cards(true);
    EXPECT_EQ(same.first, changed.first);
    EXPECT_EQ(same.second, changed.second);  // The deck stream runs on as it always has
    EXPECT_NE(changed.first, changed.second);
}

TEST_F(Controller, TournamentBlindsRiseEveryNHandsWithAntes) {
    ControllerOptions o = options(5);
    o.setup = fast_tournament(LevelUnit::Hands, 2);
    std::vector<int> big_blinds;
    std::vector<bool> changed;
    {
        LocalGameController c(o);
        for (int hand = 0; hand < 7 && c.snapshot().phase != ControllerPhase::SessionOver; ++hand) {
            if (hand > 0) {
                ASSERT_TRUE(c.next_hand());
            }
            const TableSnapshot& s = c.snapshot();
            ASSERT_TRUE(s.tournament);
            big_blinds.push_back(s.big_blind);
            changed.push_back(s.tournament->level_changed);
            EXPECT_EQ(s.tournament->level, hand / 2 + 1);
            if (s.big_blind > 20) {
                EXPECT_EQ(s.ante, s.big_blind);
                EXPECT_EQ(s.ante_type, AnteType::BigBlind);
            }
            const bool announces = std::any_of(s.action_log.begin(), s.action_log.end(), [](const std::string& line) {
                return line.rfind("Blinds up: level", 0) == 0;
            });
            EXPECT_EQ(announces, s.tournament->level_changed);
            play_hand_out(c, check_or_fold);
        }
    }
    ASSERT_EQ(big_blinds.size(), 7u);
    EXPECT_EQ(big_blinds, (std::vector<int>{20, 20, 30, 30, 40, 40, 60}));
    EXPECT_EQ(changed, (std::vector<bool>{false, false, true, false, true, false, true}));

    const auto lines = read_json_lines(hands());
    ASSERT_EQ(lines.size(), 7u);
    for (std::size_t i = 0; i < lines.size(); ++i) {
        EXPECT_EQ(lines[i]["bb"], big_blinds[i]);
        EXPECT_EQ(lines[i]["lvl"], static_cast<int>(i / 2 + 1));
        EXPECT_EQ(lines[i].contains("ante"), i >= 2);
        int stacks = 0;
        for (const json& seat : lines[i]["seats"]) stacks += seat["st"].get<int>();
        EXPECT_EQ(stacks, 6000) << "hand " << i + 1;  // Before antes and blinds, every chip
    }
    EXPECT_EQ(lines[2]["at"], "bb");
    EXPECT_EQ(lines[2]["post"]["ante"].size(), 1u);
    EXPECT_EQ(lines[2]["pre"]["pot"], 15 + 30 + 30);

    const auto summary = read_json_lines(sessions());
    ASSERT_EQ(summary.size(), 1u);
    EXPECT_EQ(summary[0]["mode"], "T");
    EXPECT_EQ(summary[0]["lvl"], 4);
    EXPECT_EQ(summary[0]["bb"], 20);
    EXPECT_EQ(summary[0]["sched"]["unit"], "hands");
    EXPECT_EQ(summary[0]["sched"]["len"], 2);
    EXPECT_EQ(summary[0]["sched"]["at"], "bb");
    EXPECT_EQ(summary[0]["sched"]["lv"][1], json::array({15, 30, 30}));
    EXPECT_FALSE(summary[0].contains("place"));  // Not over yet
}

TEST_F(Controller, MinutesLevelsMoveUpAtTheNextHandAndPauseStopsTheClock) {
    ControllerOptions o = options(6);
    o.setup = fast_tournament(LevelUnit::Minutes, 1, AnteType::PerPlayer);
    LocalGameController c(o);
    play_hand_out(c, check_or_fold);
    ASSERT_NE(c.snapshot().phase, ControllerPhase::SessionOver);

    c.set_clock_paused(true);
    EXPECT_TRUE(c.snapshot().tournament->paused);
    for (int i = 0; i < 90; ++i) c.tick(1000.0);
    EXPECT_NEAR(c.snapshot().tournament->seconds_until_next, 60.0, 1e-9);
    c.set_clock_paused(false);

    for (int i = 0; i < 59; ++i) c.tick(1000.0);
    EXPECT_NEAR(c.snapshot().tournament->seconds_until_next, 1.0, 1e-9);
    c.tick(5000.0);  // A stalled frame counts one second
    EXPECT_LE(c.snapshot().tournament->seconds_until_next, 0.0);
    EXPECT_EQ(c.snapshot().big_blind, 20);  // The finished hand keeps its blinds

    ASSERT_TRUE(c.next_hand());
    EXPECT_EQ(c.snapshot().big_blind, 30);
    EXPECT_EQ(c.snapshot().tournament->level, 2);
    EXPECT_EQ(c.snapshot().ante_type, AnteType::PerPlayer);
    EXPECT_EQ(c.snapshot().ante, 4);  // 30 / 8, tidied
    EXPECT_NE(std::find(c.snapshot().action_log.begin(), c.snapshot().action_log.end(),
                        "Everyone posts an ante of 4"),
              c.snapshot().action_log.end());
}

TEST_F(Controller, AShortAntesAllInIsLogged) {
    // A per-player ante bigger than some stacks: those seats are all in on the ante.
    ControllerOptions o = options(8);
    o.setup = fast_tournament(LevelUnit::Hands, 50, AnteType::PerPlayer);
    o.setup.ante_from_level = 1;
    o.setup.levels = {{10, 20, 30, AnteType::PerPlayer}};
    o.setup.starting_bb = 10;
    LocalGameController c(o);
    bool short_seen = false;
    for (int hand = 0; hand < 60 && !short_seen && c.snapshot().phase != ControllerPhase::SessionOver; ++hand) {
        if (hand > 0) {
            ASSERT_TRUE(c.next_hand());
        }
        for (const std::string& line : c.snapshot().action_log) {
            if (line.find("posts an ante of") != std::string::npos && line.find("(all-in)") != std::string::npos) {
                short_seen = true;
            }
        }
        play_hand_out(c, check_or_fold);  // Hero's stack shrinks by the antes until one is short
    }
    EXPECT_TRUE(short_seen);
}

namespace {

std::vector<std::string> posts_for(std::array<int, kMaxSeats> stacks, BlindLevel level) {
    GameConfig config;
    config.stacks = stacks;
    config.first_button = 0;
    config.hero_seat = std::nullopt;
    config.small_blind = level.small_blind;
    config.big_blind = level.big_blind;
    config.ante = level.ante;
    config.ante_type = level.ante_type;
    GameEngine engine(config);
    engine.start_hand();
    return posting_lines(engine.state(), {"P0", "P1", "P2", "P3", "P4", "P5"});
}

}  // namespace

TEST(PostingLines, TheClassicBlindsAreUnchanged) {
    EXPECT_EQ(posts_for({1000, 1000, 1000, 0, 0, 0}, BlindLevel{}),
              (std::vector<std::string>{"SB P1 posts 10", "BB P2 posts 20"}));
}

TEST(PostingLines, AShortBlindSaysAllIn) {
    EXPECT_EQ(posts_for({1000, 1000, 15, 0, 0, 0}, BlindLevel{}),
              (std::vector<std::string>{"SB P1 posts 10", "BB P2 posts 15 (all-in)"}));
}

TEST(PostingLines, ABlindSeatAllInFromItsAntePostsNoBlind) {
    // Heads-up, an ante of 3 each: the big blind has 3, all of it the ante.
    EXPECT_EQ(posts_for({1000, 3, 0, 0, 0, 0}, BlindLevel{10, 20, 3, AnteType::PerPlayer}),
              (std::vector<std::string>{"Everyone posts an ante of 3", "BTN P0 posts 10",
                                        "BB P1 posts no blind (all in from the ante)"}));
    // Short of the ante itself: that line says all-in too.
    EXPECT_EQ(posts_for({1000, 1000, 2, 0, 0, 0}, BlindLevel{10, 20, 3, AnteType::PerPlayer}),
              (std::vector<std::string>{"Everyone posts an ante of 3", "BB P2 posts an ante of 2 (all-in)",
                                        "SB P1 posts 10", "BB P2 posts no blind (all in from the ante)"}));
}

TEST(PostingLines, ABigBlindAllInOnItsBlindPostsNoAnte) {
    EXPECT_EQ(posts_for({1000, 1000, 15, 0, 0, 0}, BlindLevel{10, 20, 20, AnteType::BigBlind}),
              (std::vector<std::string>{"SB P1 posts 10", "BB P2 posts 15 (all-in)"}));
    // Short of the ante only: the ante line says so.
    EXPECT_EQ(posts_for({1000, 1000, 25, 0, 0, 0}, BlindLevel{10, 20, 20, AnteType::BigBlind}),
              (std::vector<std::string>{"SB P1 posts 10", "BB P2 posts 20", "BB P2 posts the ante, 5 (all-in)"}));
    EXPECT_EQ(posts_for({1000, 1000, 1000, 0, 0, 0}, BlindLevel{10, 20, 20, AnteType::BigBlind}),
              (std::vector<std::string>{"SB P1 posts 10", "BB P2 posts 20", "BB P2 posts the ante, 20"}));
}

TEST_F(Controller, HeroFinishingPlaceIsReportedAndLogged) {
    std::set<int> places;
    for (std::uint64_t seed = 1; seed <= 6; ++seed) {
        ControllerOptions o = options(seed);
        o.log_dir = dir_ / std::to_string(seed);
        o.setup = fast_tournament(LevelUnit::Hands, 3);
        o.setup.starting_bb = 10;
        std::optional<int> place;
        int alive = 0;
        {
            LocalGameController c(o);
            for (int hand = 0; hand < 300 && c.snapshot().phase != ControllerPhase::SessionOver; ++hand) {
                if (hand > 0) {
                    ASSERT_TRUE(c.next_hand());
                }
                EXPECT_FALSE(c.snapshot().session.hero_place);
                play_hand_out(c, shove);
            }
            const TableSnapshot& s = c.snapshot();
            ASSERT_EQ(s.phase, ControllerPhase::SessionOver);
            place = s.session.hero_place;
            ASSERT_TRUE(place);
            for (int seat = 1; seat < kMaxSeats; ++seat) alive += s.seats[seat].status != SeatStatus::Busted ? 1 : 0;
            if (s.session.hero_busted) {
                EXPECT_GE(*place, 1 + alive);
                EXPECT_LE(*place, 6);
            } else {
                EXPECT_EQ(*place, 1);
            }
            EXPECT_GE(s.session.level_reached, 1);
        }
        places.insert(*place);
        const auto summary = read_json_lines(o.log_dir / "session_summary.jsonl");
        ASSERT_EQ(summary.size(), 1u);
        EXPECT_EQ(summary[0]["place"], *place);
        EXPECT_EQ(summary[0]["done"], true);
    }
    EXPECT_GE(places.size(), 2u);
}
