#pragma once

#include <cstdint>

#include "lt/hook/hook_manager.h"

namespace lt::hook {

// Un gancho con la firma de su función a la vista: llamar a la original o cambiar la
// sustitución deja de necesitar conversiones a mano.
//
//   std::uint64_t mine(std::uint64_t a, std::uint64_t b);
//   auto hook = install_typed(manager, rva, &mine, result);
//   hook.original(1, 2);
template <class Signature>
class TypedHook;

template <class Result, class... Arguments>
class TypedHook<Result(Arguments...)> {
public:
    using Function = Result (*)(Arguments...);

    TypedHook() = default;
    explicit TypedHook(Hook* hook) : hook_(hook) {}

    explicit operator bool() const { return hook_ != nullptr; }
    Hook* get() const { return hook_; }

    Result original(Arguments... arguments) const
    {
        return reinterpret_cast<Function>(hook_->original())(arguments...);
    }

    bool enabled() const { return hook_->enabled(); }
    void set_enabled(bool enabled) const { hook_->set_enabled(enabled); }
    void set_target(Function replacement) const { hook_->set_target(reinterpret_cast<void*>(replacement)); }

private:
    Hook* hook_ = nullptr;
};

template <class Result, class... Arguments>
TypedHook<Result(Arguments...)> install_typed(HookManager& manager, std::uint32_t rva,
    Result (*replacement)(Arguments...), HookResult& result, bool start_enabled = true)
{
    return TypedHook<Result(Arguments...)>(
        manager.install(rva, reinterpret_cast<void*>(replacement), result, start_enabled));
}

} // namespace lt::hook
