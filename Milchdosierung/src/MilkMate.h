/**
 * @file MilkMate.h
 * @brief Shared configuration and types for the MilkMate devices.
 */

#ifndef MILKMATE_H_
#define MILKMATE_H_

// All four pump PWM outputs share TIM1. The DRV8874 supports up to 100 kHz.
#ifndef PUMP_PWM_FREQUENCY_HZ
#define PUMP_PWM_FREQUENCY_HZ 14000         // 200 - 100000 Hz
#endif

#define MotorIndexFromMilkmate_h 3 // Pump 0..3 on the MilkMate board.

static_assert(PUMP_PWM_FREQUENCY_HZ >= 200 && PUMP_PWM_FREQUENCY_HZ <= 100000,
              "Pump PWM frequency must be between 200 Hz and 100 kHz.");

#endif /* MILKMATE_H_ */

