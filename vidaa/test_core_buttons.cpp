#include "pad_buttons.h"
#include <libchiaking/detail/controllers/controller_state.hpp>

using libchiaking::controllers::ControllerButton;
static_assert(CROSS == static_cast<unsigned>(ControllerButton::cross));
static_assert(CIRCLE == static_cast<unsigned>(ControllerButton::moon));
static_assert(SQUARE == static_cast<unsigned>(ControllerButton::box));
static_assert(TRIANGLE == static_cast<unsigned>(ControllerButton::pyramid));
static_assert(LEFT == static_cast<unsigned>(ControllerButton::dpad_left));
static_assert(RIGHT == static_cast<unsigned>(ControllerButton::dpad_right));
static_assert(UP == static_cast<unsigned>(ControllerButton::dpad_up));
static_assert(DOWN == static_cast<unsigned>(ControllerButton::dpad_down));
static_assert(L1 == static_cast<unsigned>(ControllerButton::l1));
static_assert(R1 == static_cast<unsigned>(ControllerButton::r1));
static_assert(L3 == static_cast<unsigned>(ControllerButton::l3));
static_assert(R3 == static_cast<unsigned>(ControllerButton::r3));
static_assert(OPTIONS == static_cast<unsigned>(ControllerButton::options));
static_assert(SHARE == static_cast<unsigned>(ControllerButton::share));
static_assert(TOUCH == static_cast<unsigned>(ControllerButton::touchpad));
static_assert(PS == static_cast<unsigned>(ControllerButton::ps));

static_assert(((L2 | R2) & libchiaking::controllers::ControllerState::button_mask) == 0);

int main() { return 0; }
