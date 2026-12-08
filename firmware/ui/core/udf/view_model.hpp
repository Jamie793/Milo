#pragma once

#include <functional>
#include <utility>
#include <variant>

namespace UI::Core::Udf {

/**
 * @brief Lightweight MVVM + UDF (Unidirectional Data Flow) ViewModel base.
 *
 * Data flows strictly in one direction:
 *   View --(Intent)--> ViewModel::dispatch() --(reduce)--> State --(observe_state)--> View::render()
 *                                            \-(emit_effect)-> Effect --(observe_effect)-> Coordinator
 */
template <typename State, typename Intent, typename Effect = std::monostate>
class ViewModel {
public:
    using StateListener = std::function<void(const State &)>;
    using EffectListener = std::function<void(const Effect &)>;

    explicit ViewModel(State initial = State{}) noexcept : state_(std::move(initial)) {}
    virtual ~ViewModel() = default;

    ViewModel(const ViewModel &) = delete;
    ViewModel &operator=(const ViewModel &) = delete;

    [[nodiscard]] const State &state() const noexcept
    {
        return state_;
    }

    void observe_state(StateListener listener)
    {
        state_listener_ = std::move(listener);
        if (state_listener_) {
            state_listener_(state_);
        }
    }

    void observe_effect(EffectListener listener)
    {
        effect_listener_ = std::move(listener);
    }

    virtual void dispatch(const Intent &intent) = 0;

protected:
    template <typename Mutator>
    void reduce(Mutator &&mutator)
    {
        mutator(state_);
        if (state_listener_) {
            state_listener_(state_);
        }
    }

    void emit_effect(const Effect &effect)
    {
        if (effect_listener_) {
            effect_listener_(effect);
        }
    }

    State state_{};

private:
    StateListener state_listener_;
    EffectListener effect_listener_;
};

} // namespace UI::Core::Udf
