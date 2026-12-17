/**
 * @file
 * @brief Connects the touchscreen controls to automatic and manual dosing.
 */
#include "Dosierung/Dosierung.h"
#include "MilkMatePinMap.h"
#include "Riverdi-RVT43/Riverdi-RVT43.h"

#include <cmath>
#include <cstdio>

#define WITH_FLOWMETER 1

int main()
{
    using Button = RiverdiRVT43::Button;

    constexpr int MotorIndex = MotorIndexFromMilkmate_h; // Pump 0..3 on the MilkMate board.
    constexpr int PollIntervalMs = 10;
    const PumpParameters pumpParameters = {
        milk_pins::MOTOR_PWM[MotorIndex],
        milk_pins::MOTOR_DIR,
        milk_pins::MOTOR_ENABLE[MotorIndex],
        milk_pins::MOTOR_ERROR[MotorIndex],
        1.4f, 12.0f, 3.6f // Estimated flow in l/min at 12 V (without a flowmeter).
    };

#if WITH_FLOWMETER
    const FlowMeterParameters flowMeterParameters = {
        milk_pins::FLOW_SDA, milk_pins::FLOW_SCL, 0x10
    };
    Dosierung dosing(pumpParameters, flowMeterParameters);
#else
    Dosierung dosing(pumpParameters);
#endif
    dosing.setVolumeCorrection(-5.0f);
 //   dosing.pump.ignoreError();

    const FlowMeter *const flowMeter = dosing.flowmeter.get();
    RiverdiRVT43 display(RiverdiRVT43::View::Buttons, flowMeter != nullptr);
    while (display.getState() == RiverdiRVT43::State::Initializing) {
        thread_sleep_for(PollIntervalMs);
    }


    Button active = Button::None;
    bool stopping = false;

    
    DigitalOut userLed(LED1, 1);

    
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

        #if 0
        printf("BubbleDetectionLevel %d \n", dosing.flowmeter->getBubbleDetectionLevel());
        #endif

        display.setButtons(active, readyToDose);
        if (flowMeter) {
            const auto volumeMl = static_cast<int32_t>(std::lround(flowMeter->getVolumeShortTerm()));
            display.setFlowMeterStatus(volumeMl, dosing.getBubbleState() > 0);
        }
        thread_sleep_for(PollIntervalMs);
    }

    dosing.pump.disable();
    dosing.stop();
    std::printf("Display error\n");
    return 1;
}
