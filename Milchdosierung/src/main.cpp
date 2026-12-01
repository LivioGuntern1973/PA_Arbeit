#include "Dosierung/Dosierung.h"
#include "MilkMatePinMap.h"
#include "Riverdi-RVT43/Riverdi-RVT43.h"

#include <cstdio>

int main()
{
    using Button = RiverdiRVT43::Button;

    constexpr int MotorIndex = 1; // Pump 2 on the MilkMate board.
    constexpr int PollIntervalMs = 10;
    const PumpParameters pumpParameters = {
        milk_pins::MOTOR_PWM[MotorIndex], milk_pins::MOTOR_DIR, milk_pins::MOTOR_ERROR[MotorIndex],
        1.4f, 12.0f, 3.6f // Estimated flow in l/min at 12 V (without a flowmeter).
    };

    DigitalOut enableMotor(milk_pins::MOTOR_ENABLE[MotorIndex], 0);
    Dosierung dosing(pumpParameters);
    RiverdiRVT43 display(RiverdiRVT43::View::Buttons);
    while (display.getState() == RiverdiRVT43::State::Initializing) {
        thread_sleep_for(PollIntervalMs);
    }

    if (display.getState() == RiverdiRVT43::State::Ready) {
        enableMotor = 1;
    }

    Button active = Button::None;
    bool stopping = false;
    while (display.getState() == RiverdiRVT43::State::Ready) {
        const bool readyToDose = dosing.getState() == 0;
        const Button pressed = display.takeButtonPress();

        if (active != Button::None) {
            if (!dosing.isPumping()) {
                active = Button::None;
                stopping = false;
            } else if (!stopping && (!readyToDose || pressed == active
                       || (active == Button::Jog && !display.isButtonHeld(Button::Jog)))) {
                dosing.stop();
                stopping = true;
            }
        } else if (readyToDose && pressed != Button::None) {
            if (pressed == Button::OnOff || pressed == Button::Jog) {
                if (pressed == Button::OnOff || display.isButtonHeld(Button::Jog)) {
                    dosing.start();
                }
            } else {
                dosing.dispenseVolume(static_cast<float>(pressed));
            }
            if (dosing.isPumping()) {
                active = pressed;
            }
        }

        display.setButtons(active, readyToDose);
        thread_sleep_for(PollIntervalMs);
    }

    enableMotor = 0;
    dosing.stop();
    std::printf("Display error\n");
    return 1;
}
