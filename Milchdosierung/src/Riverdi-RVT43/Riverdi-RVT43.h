/**
 * @file Riverdi-RVT43.h
 * @brief Threaded driver for the Riverdi RVT43HLBNWC00-B display.
 */
#ifndef RIVERDI_RVT43_H_
#define RIVERDI_RVT43_H_

// Set to 1 to rotate the portrait display and touch input by 180 degrees.
#define MILKMATE_DISPLAY_ROTATE_180 1

#include "mbed.h"
#include <atomic>
#include <cstddef>

#include "platform.h"

/**
 * @brief Display text or a portrait dosing keypad on the Riverdi RVT43HLBNWC00-B.
 *
 * A dedicated thread opens the EVE host, initializes the panel, draws frames and reads touch input.
 * The PA10 interrupt handler wakes that thread. The thread reads and clears
 * the EVE interrupt flags to confirm a display-list swap. Boot and frame waits
 * have time limits. On a display fault the thread closes the host and reports
 * State::Error.
 *
 * @par Dependencies
 * - Riverdi EVE library with the EVE_4 and IPS_43 panel configuration.
 * - Mbed host layer for 8-bit SPI in mode 0 at 1 MHz and GPIO.
 * - MilkMatePinMap.h for the display pins, including PA10 for INT_N.
 * - Mbed OS threads, flags and mutex synchronization.
 *
 * @par Usage
 * Create one RiverdiRVT43 instance for the connected display in thread context.
 * Select View::Buttons for the dosing keypad. After getState() reports State::Ready,
 * poll takeButtonPress() for new touches and isButtonHeld() for continuous touch.
 * Use setButtons() to reflect the current dosing operation. In View::Text, use setText().
 */
class RiverdiRVT43
{
public:
    /** @brief Status of the display worker and the connected panel. */
    enum class State {
        Initializing, ///< The display thread is starting or configuring the panel.
        Ready,        ///< The initial frame has been confirmed and the panel accepts updates.
        Error         ///< The worker, display initialization, drawing or touch communication failed.
    };

    enum class View { Text, Buttons };

    /** @brief The six preset values correspond to their volume in milliliters. */
    enum class Button : uint16_t {
        None, OnOff, Jog,
        Ml100 = 100, Ml200 = 200, Ml250 = 250, Ml300 = 300, Ml500 = 500, Ml1000 = 1000
    };

    enum class ButtonState { Available, Active, Disabled };

    static constexpr std::size_t MaxTextLength = 31; ///< Maximum number of printable ASCII characters.

    /**
     * @brief Start the display thread and initialize the panel asynchronously.
     *
     * Use getState() to check the result of initialization.
     * @param view The initial display view.
     * @param showFlowMeter Show the flowmeter status in the button view.
     * @pre Call from thread context after Mbed OS has started.
     */
    explicit RiverdiRVT43(View view = View::Text, bool showFlowMeter = false);

    /**
     * @brief Request shutdown and join the display thread.
     *
     * The display thread closes the EVE host, which detaches the interrupt callback.
     * @pre Call from another thread after all other callers have finished using this object.
     */
    ~RiverdiRVT43();

    /**
     * @brief Queue a centered line of text for the display thread.
     *
     * Copies the text under a mutex before returning. A newer request replaces
     * any pending text. Use getState() to check for display errors after queuing.
     *
     * @param[in] text Null-terminated string of up to MaxTextLength printable ASCII
     * characters (0x20 to 0x7E). An empty string clears the screen.
     * @retval true The text was queued for drawing.
     * @retval false The input was invalid, the text view is unused or the display is in State::Error.
     * @pre Call from thread context.
     */
    bool setText(const char *text);

    /**
     * @brief Set the active button and whether touch input is enabled.
     * Button::None makes all buttons available when enabled. Selecting a button
     * highlights it and disables the others. Passing false disables all buttons.
     * @pre Call from thread context.
     */
    void setButtons(Button active = Button::None, bool enabled = true);

    /**
     * @brief Update the short-term totalizer in whole milliliters and the bubble warning.
     * @pre Call from thread context with the flowmeter status enabled.
     */
    void setFlowMeterStatus(int32_t volumeMl, bool bubblesDetected);

    /** @brief Read a button's current display and input state from thread context. */
    ButtonState getButtonState(Button button) const;

    /** @brief Consume one new press from an enabled button, or return Button::None. */
    Button takeButtonPress();

    /** @brief Check whether the press still has contact within the same button. */
    bool isButtonHeld(Button button) const;

    /**
     * @brief Read the current display state atomically.
     *
     * @retval State::Initializing Panel initialization is in progress.
     * @retval State::Ready Panel initialization succeeded.
     * @retval State::Error A fault occurred and remains reported for this instance.
     */
    State getState() const;

private:
    static constexpr uint32_t StopFlag = 1U << 0;       ///< Request cooperative shutdown.
    static constexpr uint32_t UpdateFlag = 1U << 1;     ///< A frame update is pending.
    static constexpr uint32_t InterruptFlag = 1U << 2;  ///< PA10 detected a falling edge on INT_N.

    enum class Screen { Home, Menu, Cleaning };

    const View m_View;
    const bool m_ShowFlowMeter;
    Gpu_Hal_Context_t m_Host{};                        ///< EVE context owned by the display thread.
    mutable rtos::Mutex m_Mutex;                      ///< Protects the frame and button state shared with callers.
    char m_Text[MaxTextLength + 1]{};
    Screen m_Screen = Screen::Home;                   ///< Changed by the display thread under m_Mutex.
    Button m_ActiveButton = Button::None;
    Button m_PendingPress = Button::None;
    Button m_HeldButton = Button::None;
    bool m_ButtonsEnabled = true;
    int32_t m_VolumeMl = 0;
    bool m_BubblesDetected = false;
    bool m_TouchDown = true;                           ///< Wait for a release before accepting the first press.
    std::atomic<State> m_State{State::Initializing};   ///< Status shared with callers.
    rtos::Thread m_Thread;                             ///< Thread that owns the EVE host and processes display updates.
    bool m_ThreadStarted = false;                      ///< Tracks whether the destructor needs to join the thread.

    /** @brief Initialize the panel, process frame updates and close the host on fault or shutdown. */
    void threadTask();

    /**
     * @brief Open the host, boot EVE, configure panel timings and display the initial frame.
     *
     * Registers the PA10 callback before enabling the EVE swap interrupt.
     * @return Whether the panel is ready for updates.
     */
    bool initialize();

    /** @brief Disable interrupts and backlight when the host is healthy, then release the host. */
    void close();

    /**
     * @brief Poll an EVE boot register until it matches or the wait ends.
     * @param address Address of the 8-bit EVE register.
     * @param expected Register value required to continue booting.
     * @return Whether a successful read returned the expected value before timeout or shutdown.
     */
    bool waitForRegister(uint32_t address, uint8_t expected);

    /**
     * @brief Submit a display list for the text and wait for its frame swap.
     * @param text Validated, null-terminated copy of the queued text.
     * @return Whether the frame swap was confirmed.
     */
    bool drawText(const char *text);

    bool drawFrame();
    bool drawButtons(Button active, bool enabled, int32_t volumeMl, bool bubblesDetected);
    bool drawMenu();
    bool drawCleaning(uint16_t remainingMs);
    bool runCleaning();
    bool readTouch();
    bool writeCommands(const uint32_t *commands, std::size_t wordCount);

    /**
     * @brief Wait for and acknowledge the EVE display-list swap interrupt.
     * @return Whether INT_SWAP was read successfully within the frame wait.
     */
    bool waitForSwap();

    /**
     * @brief Check whether the host is open and healthy between transfers.
     * @return Whether the current HAL status is GPU_HAL_OPENED.
     */
    bool hostReady() const;

    /**
     * @brief Check the display thread's shutdown flag.
     * @return Whether shutdown has been requested.
     * @pre Call from the display thread.
     */
    static bool stopRequested();

    /**
     * @brief Signal the display thread from the PA10 interrupt handler.
     * @param context Pointer to the RiverdiRVT43 instance registered with the host.
     */
    static void onInterrupt(void *context);
};

#endif /* RIVERDI_RVT43_H_ */
