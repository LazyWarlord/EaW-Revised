#include "galactic_support.hpp"
#include "production_private.hpp"
#include "../support/result.hpp"
#include "../../apps/viewer/src/galactic/map_input.hpp"
#include "../../apps/viewer/src/galactic/planet_hud.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/sim/galactic/observer.hpp"
#include "eawr/sim/galactic/production.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>

namespace {
namespace gc = eawr::sim::galactic;
namespace ui = eawr::viewer::galactic;
using eawr::campaign::GameSession;
using eawr::testing::result_diagnostic::take;
using galactic_production_test::buy;
using galactic_production_test::f;
using galactic_test::expect;

// WGUI-47/48: the queue belongs to the producer. The bar shows only the selected planet.
ui::PlanetHudView bar(const gc::GalacticSnapshot& snapshot, gc::PlanetId selected) {
    if (!selected) return ui::planet_hud_view(nullptr, false, 0, 2);
    const auto& site = snapshot.production()->planets.at(selected - 1);
    const auto rows = snapshot.observations();
    if (selected > rows.size()) throw std::runtime_error("missing planet observation");
    const auto& observation = rows[selected - 1];
    auto facts = ui::observed_hud_facts(observation, &snapshot.observer()->planets.at(selected - 1), &site, 1);
    expect(ui::publish_production_queue(facts, observation, &site, false, [](auto id) {
        return std::pair{std::to_string(id), std::string{}};
    }), "a controlled planet publishes its own queues");
    return ui::planet_hud_view(&facts, false, 0, 2);
}

// WST-38 / WGEP-35: a selection reward can remove an object. Distinguish
// an unrelated menu marker from the building's actual prerequisite.
void change_planet(bool lose_facility) {
    auto config = galactic_production_test::census_setup();
    config.rules.fiscal_cycle_frames = 300;
    config.player_economy->players.front().credits = f(200);
    auto& observer = config.observer.emplace();
    observer.human_observers = {1};
    observer.solo_reference_human = 1;
    observer.reveal_delay_seconds = f(1);
    observer.players = {{1, false, false, 0, 1, {}}};
    observer.types = {{1000, false, false, false}};
    for (const auto& planet : config.planets) {
        gc::ObserverPlanet facts;
        facts.planet = planet.id;
        facts.allegiance = facts.target_owner = facts.current_owner = facts.current_controller = 1;
        observer.planets.push_back(facts);
        observer.records.push_back({1, planet.id, true, 0, 0, gc::owner_intelligence, {}});
    }
    auto& site = config.production->planets.front();
    site.offers[0].seconds = site.offers[1].seconds = f(1);
    site.offers[1].required_structures = {{1002}};
    site.offers[1].planet_limit = 1;
    for (gc::TypeId type : {1002U, 1003U}) {
        config.census->types.push_back({type, f(0), 0});
        const auto domain = type == 1002 ? gc::ProductionDomain::ground : gc::ProductionDomain::space;
        site.objects.push_back({type + 9000, type, 1, {}, domain, gc::ProductionKind::structure});
        config.census->objects.push_back({type + 9000, type, 1, 1, 1, false, false, type});
    }
    auto game = take(GameSession::create(config));
    gc::story::EventDef event;
    event.name = "LEAVE"; event.type = "STORY_SELECT_PLANET"; event.params[0] = {"B"};
    event.reward_type = "DESTROY_OBJECT";
    take(game.install_story({}, {{1, "selection"}}, {{"selection", {}, 1, true, {event}}}));
    game.set_story_identities({{1, "A"}, {2, "B"}}, {{1, "Builder"}});
    const auto target = lose_facility ? 10002U : 10003U;
    bool removed = false;
    game.set_story_rewards([&](gc::GalacticSession& world, const auto&, const auto&) {
        take(world.despawn_script_object(target));
        removed = true;
        return eawr::core::Result<GameSession::StoryRewardOutcome>::success({true, {}});
    });

    eawr::sim::InlineExecutor executor;
    ui::MapInput input;
    const std::array<ui::InputPlanet, 2> planets{{{1, {}, 1, true}, {2, {}, 1, true}}};
    std::uint64_t sequence{};
    const auto send = [&](gc::CommandPayload payload) {
        take(game.submit({{game.completed_tick(), {1}, ++sequence}, std::move(payload)}));
    };
    const auto select = [&](gc::PlanetId id) {
        const auto effect = input.world_select(planets, id, ui::CameraState::overview);
        expect(effect.accepted && effect.tutorial, "selection reaches the campaign");
        send(gc::GuiClick{std::string(gc::story::select_planet_click) + std::to_string(effect.target)});
    };
    select(1);
    (void)take(game.step(executor));
    for (gc::TypeId type : {1001U, 1000U, 1000U})
        take(game.submit(buy(game.completed_tick(), ++sequence, input.selected, type)));
    const auto bought = take(game.step(executor)).galaxy;
    const auto& paid = bought->production()->planets.front().queues[0];
    if (paid.size() != 2) throw std::runtime_error("expected a building and a unit in the ground queue");
    expect(paid[0].build_id != paid[1].build_id && bought->player_economy()->players.front().credits == f(0),
        "WGEP-28: two distinct paid orders consume the available credits");
    for (const auto& entry : paid) {
        expect(!entry.pay_as_you_go && entry.price == f(100) && entry.builder == 1
            && std::count_if(bought->events().begin(), bought->events().end(), [&](const auto& event_row) {
                return event_row.kind == gc::GalacticEventKind::production_started && event_row.subject == 1
                    && event_row.sequence == entry.build_id && event_row.value == entry.type;
            }) == 1, "each prepaid entry matches its own start event on the selected producer");
    }
    // WGUI-170: the card may no longer be eligible for another purchase.
    const auto offers = bought->production_offers_for(1);
    expect(std::any_of(offers.begin(), offers.end(), [](const auto& offer) {
        return offer.type == 1001 && offer.already_in_production
            && offer.capability == gc::ProductionAdmission::planet_limit;
    }), "a per-planet limit blocks a new purchase while the admitted order remains");
    expect(std::any_of(bought->events().begin(), bought->events().end(), [](const auto& row) {
        return row.kind == gc::GalacticEventKind::command_rejected
            && row.value == static_cast<std::uint64_t>(gc::ProductionAdmission::credits);
    }), "a third order fails admission before any additional debit");

    unsigned completed{}, cancelled{};
    for (unsigned tick = 2; tick <= 61; ++tick) {
        if (tick == 5) {
            expect(!removed, "the purchase did not trigger the selection reward");
            select(2);
        }
        if (tick == 9) {
            input.cancel_world(planets, ui::CameraState::overview);
            expect(!input.selected, "blank overview clears the selection");
        }
        if (tick == 16) {
            send(gc::PauseGalaxy{});
            const auto paused = take(game.step(executor)).galaxy;
            select(1);
            const auto back = take(game.step(executor)).galaxy;
            expect(paused->clock().pause_depth && back->clock().galactic_frame == paused->clock().galactic_frame
                && back->production()->planets.front().queues[0] == paused->production()->planets.front().queues[0],
                "reselecting during a pause keeps the producer and its timers unchanged");
            send(gc::ResumeGalaxy{});
        }
        const auto snapshot = take(game.step(executor)).galaxy;
        const auto& queue = snapshot->production()->planets.front().queues[0];
        const auto view = bar(*snapshot, input.selected);
        expect(snapshot->player_economy()->players.front().credits == f(0), "no refund or new spending");
        if (tick >= 5 && tick < 16) {
            expect(!view.queues[0].visible && !view.queues[1].visible, "another planet or blank space hides the original queue");
            if (!lose_facility)
                expect(bar(*snapshot, 1).queues[0].build_id == paid[0].build_id, "the producer still publishes its front");
        }
        for (const auto& row : snapshot->events()) {
            if (row.kind == gc::GalacticEventKind::production_cancelled) {
                ++cancelled;
                expect(lose_facility && row.sequence == paid[0].build_id, "only the dependent order can be lost");
            }
            if (row.kind == gc::GalacticEventKind::production_completed) {
                expect(row.sequence == paid.at(completed + (lose_facility ? 1 : 0)).build_id, "original paid ID finishes");
                if (!lose_facility) expect(tick == (completed ? 61U : 31U), "each order takes 30 active frames");
                ++completed;
            }
        }
        if (!lose_facility && tick >= 31 && tick < 61)
            expect(queue.size() == 1 && queue.front().build_id == paid[1].build_id
                && queue.front().last_remaining == take(eawr::sim::math::Fixed::from_ratio(61 - tick, 30)),
                "WGEP-44: promotion starts the waiting unit with its full timer");
        if (!lose_facility && tick < 31) {
            expect(queue.size() == 2 && queue[0].build_id == paid[0].build_id && queue[1] == paid[1]
                && queue[0].start_frame == paid[0].start_frame
                && queue[0].last_remaining == take(eawr::sim::math::Fixed::from_ratio(31 - tick, 30)), "WGEP-44: only the front advances");
            if (tick == 16)
                expect(view.queues[0].build_id == paid[0].build_id && view.queues[0].percent == 50
                    && view.queues[1].build_id == paid[1].build_id, "both entries return with their progress");
        }
    }
    const auto final = game.galaxy().snapshot();
    const auto& finished = final->production()->planets.front();
    expect(removed && std::none_of(finished.objects.begin(), finished.objects.end(),
        [&](const auto& obj) { return obj.id == target; }), "the selection event despawned the expected actor");
    expect(finished.queues[0].empty() && std::count_if(finished.objects.begin(), finished.objects.end(),
        [](const auto& obj) { return obj.type == 1001; }) == (lose_facility ? 0 : 1),
        "only a completed building appears on the producer");
    expect(completed == (lose_facility ? 1U : 2U) && cancelled == (lose_facility ? 1U : 0U),
        "the independent unit survives either selection effect");
}
} // namespace

int case_galactic_ground_queue_selection_tests() {
    try {
        change_planet(false);
        change_planet(true);
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
