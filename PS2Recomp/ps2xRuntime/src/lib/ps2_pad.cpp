#include "runtime/ps2_pad.h"
#include "ps2_ilink_net.h"
#include "ps2_host_backend.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace
{
    constexpr uint8_t kPadAnalogMarker = 0x73;
    constexpr uint8_t kPadStickCenter = 0x80;

    constexpr uint16_t PAD_LEFT = 0x0080u;
    constexpr uint16_t PAD_DOWN = 0x0040u;
    constexpr uint16_t PAD_RIGHT = 0x0020u;
    constexpr uint16_t PAD_UP = 0x0010u;
    constexpr uint16_t PAD_START = 0x0008u;
    constexpr uint16_t PAD_R3 = 0x0004u;
    constexpr uint16_t PAD_L3 = 0x0002u;
    constexpr uint16_t PAD_SELECT = 0x0001u;
    constexpr uint16_t PAD_SQUARE = 0x8000u;
    constexpr uint16_t PAD_CROSS = 0x4000u;
    constexpr uint16_t PAD_CIRCLE = 0x2000u;
    constexpr uint16_t PAD_TRIANGLE = 0x1000u;
    constexpr uint16_t PAD_R1 = 0x0800u;
    constexpr uint16_t PAD_L1 = 0x0400u;
    constexpr uint16_t PAD_R2 = 0x0200u;
    constexpr uint16_t PAD_L2 = 0x0100u;

    float applyStickDeadzone(float axis)
    {
        axis = std::clamp(axis, -1.0f, 1.0f);
        constexpr float kDeadzone = 0.15f;
        if (axis > -kDeadzone && axis < kDeadzone)
        {
            return 0.0f;
        }
        const float sign = (axis < 0.0f) ? -1.0f : 1.0f;
        const float mag = (std::fabs(axis) - kDeadzone) / (1.0f - kDeadzone);
        return sign * std::clamp(mag, 0.0f, 1.0f);
    }

    uint8_t axisToStickByte(float axis)
    {
        const float shaped = applyStickDeadzone(axis);
        const float mapped = (shaped + 1.0f) * 127.5f;
        return static_cast<uint8_t>(std::lround(mapped));
    }
}

bool PSPadBackend::readState(int port, int slot, uint8_t *data, size_t size)
{
    if (!data || size < 32 || slot != 0 || port < 0 || port >= 2)
        return false;

    std::memset(data, 0, 32);
    data[0] = 0x01;
    data[1] = kPadAnalogMarker;
    data[2] = 0xFF;
    data[3] = 0xFF;
    data[4] = data[5] = data[6] = data[7] = kPadStickCenter;

    if (ps2_ilink_net::isOnlineMenuBlockingInput())
    {
        return true;
    }

    uint16_t btns = 0xFFFFu;
    static const bool drivingControls = [] {
        const char *setting = std::getenv("GT3_DRIVING_CONTROLS");
        return setting && std::strcmp(setting, "1") == 0;
    }();
    const int gamepad = port;
    const bool useGamepad = IsGamepadAvailable(gamepad);
    auto clearBit = [&btns](uint16_t mask)
    { btns &= ~mask; };

    if (useGamepad)
    {
        if (IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_LEFT_FACE_UP))
            clearBit(PAD_UP);
        if (IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_LEFT_FACE_DOWN))
            clearBit(PAD_DOWN);
        if (IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_LEFT_FACE_LEFT))
            clearBit(PAD_LEFT);
        if (IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_LEFT_FACE_RIGHT))
            clearBit(PAD_RIGHT);
        if (IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_RIGHT_FACE_DOWN))
            clearBit(PAD_CROSS);
        if (IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_RIGHT_FACE_RIGHT))
            clearBit(PAD_CIRCLE);
        if (IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_RIGHT_FACE_LEFT))
            clearBit(PAD_SQUARE);
        if (IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_RIGHT_FACE_UP))
            clearBit(PAD_TRIANGLE);
        if (IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_LEFT_TRIGGER_1))
            clearBit(PAD_L1);
        if (IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_RIGHT_TRIGGER_1))
            clearBit(PAD_R1);
        const float ltAxis = GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_LEFT_TRIGGER);
        const float rtAxis = GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_RIGHT_TRIGGER);
        const bool lt = IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_LEFT_TRIGGER_2) || (ltAxis > -0.7f);
        const bool rt = IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_RIGHT_TRIGGER_2) || (rtAxis > -0.7f);
        if (lt)
            clearBit(PAD_L2);
        if (rt)
            clearBit(PAD_R2);
        if (IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_MIDDLE_RIGHT))
            clearBit(PAD_START);
        if (IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_MIDDLE_LEFT))
            clearBit(PAD_SELECT);
        if (IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_LEFT_THUMB))
            clearBit(PAD_L3);
        if (IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_RIGHT_THUMB))
            clearBit(PAD_R3);

        const float lx = GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_LEFT_X);
        const float ly = GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_LEFT_Y);
        const float rx = GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_RIGHT_X);
        const float ry = GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_RIGHT_Y);
        data[6] = axisToStickByte(lx);
        data[7] = axisToStickByte(ly);
        data[4] = axisToStickByte(rx);
        data[5] = axisToStickByte(ry);
        if (drivingControls && (rt || lt))
        {
            if (rt) clearBit(PAD_CROSS);
            if (lt) clearBit(PAD_SQUARE);
            data[5] = rt == lt ? kPadStickCenter : (rt ? 0x00u : 0xFFu);
        }
    }
    // Merge keyboard inputs only on Port 0 (Player 1) so Port 1 (Player 2) never mirrors Player 1 keys.
    if (port == 0)
    {
        if (IsKeyDown(KEY_UP) || (!drivingControls && IsKeyDown(KEY_W)))
            clearBit(PAD_UP);
        if (IsKeyDown(KEY_DOWN) || (!drivingControls && IsKeyDown(KEY_S)))
            clearBit(PAD_DOWN);
        const bool left = IsKeyDown(KEY_LEFT) || IsKeyDown(KEY_A);
        const bool right = IsKeyDown(KEY_RIGHT) || IsKeyDown(KEY_D);
        if (left)
            clearBit(PAD_LEFT);
        if (right)
            clearBit(PAD_RIGHT);
        const bool accelerate = IsKeyDown(KEY_X) || IsKeyDown(drivingControls ? KEY_W : KEY_SPACE);
        const bool brake = IsKeyDown(KEY_Z) || IsKeyDown(KEY_KP_0) || (drivingControls && IsKeyDown(KEY_S));
        if (accelerate)
            clearBit(PAD_CROSS);
        if (IsKeyDown(KEY_C) || IsKeyDown(KEY_ESCAPE) || (drivingControls && IsKeyDown(KEY_SPACE)))
            clearBit(PAD_CIRCLE);
        if (brake)
            clearBit(PAD_SQUARE);
        if (drivingControls)
        {
            if (left != right) data[6] = left ? 0x00u : 0xFFu;
            if (accelerate != brake) data[5] = accelerate ? 0x00u : 0xFFu;
        }
        if (IsKeyDown(KEY_V) || IsKeyDown(KEY_KP_1))
            clearBit(PAD_TRIANGLE);
        if (IsKeyDown(KEY_Q))
            clearBit(PAD_L1);
        if (IsKeyDown(KEY_E))
            clearBit(PAD_R1);
        if (IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_ONE))
            clearBit(PAD_L2);
        if (IsKeyDown(KEY_RIGHT_SHIFT) || IsKeyDown(KEY_THREE))
            clearBit(PAD_R2);
        if (IsKeyDown(KEY_ENTER))
            clearBit(PAD_START);
        if (IsKeyDown(KEY_TAB))
            clearBit(PAD_SELECT);
        if (IsKeyDown(KEY_LEFT_CONTROL))
            clearBit(PAD_L3);
        if (IsKeyDown(KEY_RIGHT_CONTROL))
            clearBit(PAD_R3);
    }

    data[2] = static_cast<uint8_t>(btns & 0xFF);
    data[3] = static_cast<uint8_t>(btns >> 8);
    return true;
}
