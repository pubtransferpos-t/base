#include "HydraRuntime.hpp"
#include "X64Hook.hpp"
#include <cstring>
#include <algorithm>
#include <sstream>

namespace hydra {

template<class T>
bool Il2CppRuntime::Resolve(const char* name, T& target, std::string& missing) {
    target = reinterpret_cast<T>(GetProcAddress(gameAssembly_, name));
    if (target) return true;
    if (!missing.empty()) missing += ", ";
    missing += name;
    return false;
}

bool Il2CppRuntime::Attach(HMODULE gameAssembly, std::string& error) {
    if (!gameAssembly) { error = "GameAssembly.dll is not loaded"; return false; }
    gameAssembly_ = gameAssembly;
    bool ok = true;
#define RESOLVE(member, symbol) ok = Resolve(symbol, api_.member, error) && ok
    RESOLVE(domain_get, "il2cpp_domain_get");
    RESOLVE(domain_get_assemblies, "il2cpp_domain_get_assemblies");
    RESOLVE(assembly_get_image, "il2cpp_assembly_get_image");
    RESOLVE(image_get_name, "il2cpp_image_get_name");
    RESOLVE(class_from_name, "il2cpp_class_from_name");
    RESOLVE(class_get_methods, "il2cpp_class_get_methods");
    RESOLVE(method_get_token, "il2cpp_method_get_token");
    RESOLVE(method_get_name, "il2cpp_method_get_name");
    RESOLVE(method_get_param_count, "il2cpp_method_get_param_count");
    RESOLVE(class_get_field_from_name, "il2cpp_class_get_field_from_name");
    RESOLVE(field_get_value, "il2cpp_field_get_value");
    RESOLVE(field_set_value, "il2cpp_field_set_value");
    RESOLVE(field_static_get_value, "il2cpp_field_static_get_value");
    RESOLVE(field_static_set_value, "il2cpp_field_static_set_value");
    RESOLVE(runtime_invoke, "il2cpp_runtime_invoke");
    RESOLVE(object_get_class, "il2cpp_object_get_class");
    RESOLVE(object_unbox, "il2cpp_object_unbox");
    RESOLVE(string_new_utf16, "il2cpp_string_new_utf16");
    RESOLVE(string_length, "il2cpp_string_length");
    RESOLVE(string_chars, "il2cpp_string_chars");
    RESOLVE(thread_current, "il2cpp_thread_current");
    RESOLVE(thread_attach, "il2cpp_thread_attach");
    RESOLVE(class_get_method_from_name, "il2cpp_class_get_method_from_name");
    RESOLVE(class_get_parent, "il2cpp_class_get_parent");
    RESOLVE(array_length, "il2cpp_array_length");
    RESOLVE(class_get_type, "il2cpp_class_get_type");
    RESOLVE(type_get_object, "il2cpp_type_get_object");
#undef RESOLVE
    // Optional exports (the runtime is still usable without them).
    api_.object_new = reinterpret_cast<ObjectNew>(GetProcAddress(gameAssembly_, "il2cpp_object_new"));
    api_.class_get_nested_types = reinterpret_cast<ClassGetNestedTypes>(GetProcAddress(gameAssembly_, "il2cpp_class_get_nested_types"));
    api_.method_get_param = reinterpret_cast<MethodGetParam>(GetProcAddress(gameAssembly_, "il2cpp_method_get_param"));
    api_.type_get_name = reinterpret_cast<TypeGetName>(GetProcAddress(gameAssembly_, "il2cpp_type_get_name"));
    api_.class_get_name = reinterpret_cast<ClassGetName>(GetProcAddress(gameAssembly_, "il2cpp_class_get_name"));
    api_.image_get_class_count = reinterpret_cast<ImageGetClassCount>(GetProcAddress(gameAssembly_, "il2cpp_image_get_class_count"));
    api_.image_get_class = reinterpret_cast<ImageGetClass>(GetProcAddress(gameAssembly_, "il2cpp_image_get_class"));
    return ok;
}

bool Il2CppRuntime::IsReady() const noexcept {
    return gameAssembly_ && api_.domain_get && api_.domain_get_assemblies &&
        api_.assembly_get_image && api_.image_get_name && api_.class_from_name &&
        api_.class_get_methods && api_.method_get_token && api_.method_get_name &&
        api_.method_get_param_count && api_.runtime_invoke && api_.thread_current;
}

bool Il2CppRuntime::EnsureCurrentThreadAttached(std::string& error) const {
    if (!IsReady()) { error = "IL2CPP API is not initialized"; return false; }
    if (api_.thread_current()) return true;
    if (!api_.thread_attach) { error = "il2cpp_thread_attach is unavailable"; return false; }
    void* domain = api_.domain_get();
    if (!domain || !api_.thread_attach(domain)) { error = "Could not attach current thread to IL2CPP"; return false; }
    return api_.thread_current() != nullptr;
}

void* Il2CppRuntime::FindClass(const char* imageName, const char* namespc, const char* typeName) const {
    if (!IsReady() || !imageName || !namespc || !typeName) return nullptr;
    void* domain = api_.domain_get();
    if (!domain) return nullptr;
    std::size_t count = 0;
    void** assemblies = api_.domain_get_assemblies(domain, &count);
    for (std::size_t i = 0; assemblies && i < count; ++i) {
        void* image = api_.assembly_get_image(assemblies[i]);
        const char* name = image ? api_.image_get_name(image) : nullptr;
        if (!name || std::strcmp(name, imageName) != 0) continue;
        if (void* klass = api_.class_from_name(image, namespc, typeName)) return klass;
    }
    return nullptr;
}

const void* Il2CppRuntime::FindMethod(void* klass, std::uint32_t token, const char* name,
                                      std::uint8_t parameterCount) const {
    if (!klass || !token || !IsReady()) return nullptr;
    void* iterator = nullptr;
    const void* result = nullptr;
    while (const void* method = api_.class_get_methods(klass, &iterator)) {
        if (api_.method_get_token(method) != token) continue;
        if (name) {
            const char* actual = api_.method_get_name(method);
            if (!actual || std::strcmp(actual, name) != 0) continue;
        }
        if (api_.method_get_param_count(method) != parameterCount) continue;
        if (result) return nullptr;
        result = method;
    }
    return result;
}

int Il2CppRuntime::CountCodeSharers(const void* methodInfo) const {
    if (!methodInfo) return -1;
    if (!codeIndexBuilt_) {
        codeIndexBuilt_ = true;
        if (api_.domain_get && api_.domain_get_assemblies && api_.assembly_get_image && api_.image_get_class_count &&
            api_.image_get_class && api_.class_get_methods) {
            std::size_t count = 0;
            void** assemblies = api_.domain_get_assemblies(api_.domain_get(), &count);
            std::unordered_map<const void*, bool> seenMethods;
            for (std::size_t a = 0; assemblies && a < count; ++a) {
                void* image = api_.assembly_get_image(assemblies[a]);
                if (!image) continue;
                const std::uint32_t classes = api_.image_get_class_count(image);
                for (std::uint32_t c = 0; c < classes; ++c) {
                    void* klass = api_.image_get_class(image, c);
                    if (!klass) continue;
                    void* iterator = nullptr;
                    while (const void* method = api_.class_get_methods(klass, &iterator)) {
                        if (!seenMethods.emplace(method, true).second) continue;   // same MethodInfo reached twice
                        const void* code = reinterpret_cast<const MethodInfoPrefix*>(method)->methodPointer;
                        if (code) ++codeUse_[code];
                    }
                }
            }
            codeIndexOk_ = !codeUse_.empty();
        }
    }
    if (!codeIndexOk_) return -1;
    const void* code = reinterpret_cast<const MethodInfoPrefix*>(methodInfo)->methodPointer;
    auto it = codeUse_.find(code);
    return it == codeUse_.end() ? 0 : it->second - 1;
}

const void* Il2CppRuntime::FindMethodInClass(void* klass, const char* name, int parameterCount) const {
    if (!klass || !name || !api_.class_get_methods) return nullptr;
    void* iterator = nullptr;
    const void* result = nullptr;
    while (const void* method = api_.class_get_methods(klass, &iterator)) {
        const char* actual = api_.method_get_name(method);
        if (!actual || std::strcmp(actual, name) != 0) continue;
        if (parameterCount >= 0 && api_.method_get_param_count(method) != static_cast<std::uint32_t>(parameterCount)) continue;
        if (result) return nullptr;   // overloaded with the same arity: refuse to guess
        result = method;
    }
    return result;
}

const void* Il2CppRuntime::FindMethodWithParamType(void* klass, const char* name, int parameterCount,
                                                   std::uint32_t paramIndex, const char* typeNameContains) const {
    if (!klass || !name || !typeNameContains || !api_.class_get_methods || !api_.method_get_param || !api_.type_get_name) return nullptr;
    void* iterator = nullptr;
    const void* result = nullptr;
    while (const void* method = api_.class_get_methods(klass, &iterator)) {
        const char* actual = api_.method_get_name(method);
        if (!actual || std::strcmp(actual, name) != 0) continue;
        if (api_.method_get_param_count(method) != static_cast<std::uint32_t>(parameterCount) || paramIndex >= static_cast<std::uint32_t>(parameterCount)) continue;
        const void* type = api_.method_get_param(method, paramIndex);
        const char* typeName = type ? api_.type_get_name(type) : nullptr;
        if (!typeName || !std::strstr(typeName, typeNameContains)) continue;
        if (result) return nullptr;
        result = method;
    }
    return result;
}

void* Il2CppRuntime::FindNestedClass(void* klass, const char* nestedName) const {
    if (!klass || !nestedName || !api_.class_get_nested_types || !api_.class_get_name) return nullptr;
    void* iterator = nullptr;
    while (void* nested = api_.class_get_nested_types(klass, &iterator)) {
        const char* name = api_.class_get_name(nested);
        if (name && std::strcmp(name, nestedName) == 0) return nested;
    }
    return nullptr;
}

bool Il2CppRuntime::GetStaticValueFieldOfClass(void* klass, const char* fieldName, void* out) const {
    if (!klass || !out || !api_.field_static_get_value) return false;
    void* field = FindFieldInHierarchy(klass, fieldName);
    // DestroyableSingleton<T> (HudManager, RoleManager, MapBehaviour...) keeps its instance in "_instance".
    if (!field && fieldName && std::strcmp(fieldName, "Instance") == 0) field = FindFieldInHierarchy(klass, "_instance");
    if (!field) return false;
    api_.field_static_get_value(field, out);
    return true;
}

void* Il2CppRuntime::InvokeTyped(void* instance, const char* name, int arity, std::uint32_t paramIndex,
                                 const char* typeNameContains, void** args, std::string* error) const {
    if (!instance || !api_.object_get_class) return nullptr;
    for (void* current = api_.object_get_class(instance); current; current = api_.class_get_parent ? api_.class_get_parent(current) : nullptr) {
        if (const void* method = FindMethodWithParamType(current, name, arity, paramIndex, typeNameContains))
            return Invoke(method, instance, args, error);
    }
    LogOnce(std::string("Typed method lookup failed: ") + name + "/" + std::to_string(arity) + " (" + typeNameContains + ")");
    return nullptr;
}

const void* Il2CppRuntime::FindMethodByName(void* klass, const char* name, int parameterCount) const {
    const void* found = FindMethodByNameQuiet(klass, name, parameterCount);
    if (!found && klass && name) {
        const char* cls = api_.class_get_name ? api_.class_get_name(klass) : "?";
        LogOnce(std::string("Method lookup failed (missing or ambiguous overload): ") + (cls ? cls : "?") + "." + name + "/" + std::to_string(parameterCount));
    }
    return found;
}

const void* Il2CppRuntime::FindMethodByNameQuiet(void* klass, const char* name, int parameterCount) const {
    if (!klass || !name || !api_.class_get_methods) return nullptr;
    // Walk the inheritance chain because many Among Us gameplay methods are declared
    // on a base class (for example InnerNetObject / InnerNetClient).
    for (void* current = klass; current; current = api_.class_get_parent ? api_.class_get_parent(current) : nullptr) {
        void* iterator = nullptr;
        const void* result = nullptr;
        while (const void* method = api_.class_get_methods(current, &iterator)) {
            const char* actual = api_.method_get_name(method);
            if (!actual || std::strcmp(actual, name) != 0) continue;
            if (parameterCount >= 0 && api_.method_get_param_count(method) != static_cast<std::uint32_t>(parameterCount)) continue;
            if (result) return nullptr;
            result = method;
        }
        if (result) return result;
    }
    return nullptr;
}

void* Il2CppRuntime::Invoke(const void* method, void* instance, void** args, std::string* error) const {
    if (!method || !api_.runtime_invoke) { if (error) *error = "runtime_invoke called with null method"; return nullptr; }
    void* exception = nullptr;
    void* result = api_.runtime_invoke(method, instance, args, &exception);
    if (exception && error) *error = "IL2CPP method raised an exception";
    return exception ? nullptr : result;
}

void* Il2CppRuntime::InvokeByName(void* instance, const char* methodName, int parameterCount,
                                  void** args, std::string* error) const {
    if (!instance || !api_.object_get_class) return nullptr;
    void* klass = api_.object_get_class(instance);
    const void* method = FindMethodByName(klass, methodName, parameterCount);
    return Invoke(method, instance, args, error);
}

void Il2CppRuntime::LogMissingField(void* instance, const char* fieldName) const {
    void* klass = api_.object_get_class ? api_.object_get_class(instance) : nullptr;
    const char* cls = (klass && api_.class_get_name) ? api_.class_get_name(klass) : "?";
    LogOnce(std::string("Field not found: ") + (cls ? cls : "?") + "." + fieldName);
}

void* Il2CppRuntime::FindFieldInHierarchy(void* klass, const char* fieldName) const {
    if (!klass || !fieldName || !api_.class_get_field_from_name) return nullptr;
    for (void* current = klass; current; current = api_.class_get_parent ? api_.class_get_parent(current) : nullptr) {
        if (void* field = api_.class_get_field_from_name(current, fieldName)) return field;
    }
    return nullptr;
}

void* Il2CppRuntime::GetObjectField(void* instance, const char* fieldName) const {
    if (!instance || !fieldName || !api_.object_get_class || !api_.field_get_value) return nullptr;
    void* field = FindFieldInHierarchy(api_.object_get_class(instance), fieldName);
    if (!field) { LogMissingField(instance, fieldName); return nullptr; }
    void* value = nullptr;
    api_.field_get_value(instance, field, &value);
    return value;
}

bool Il2CppRuntime::SetObjectField(void* instance, const char* fieldName, void* value) const {
    if (!instance || !fieldName || !api_.object_get_class || !api_.field_set_value) return false;
    void* field = FindFieldInHierarchy(api_.object_get_class(instance), fieldName);
    if (!field) return false;
    // il2cpp_field_set_value takes the object reference itself for reference-type fields (only value types
    // are passed by address); passing &value would store a stack address into the game object.
    api_.field_set_value(instance, field, value);
    return true;
}

bool Il2CppRuntime::GetValueField(void* instance, const char* fieldName, void* out, std::size_t) const {
    if (!instance || !fieldName || !out || !api_.object_get_class || !api_.field_get_value) return false;
    void* field = FindFieldInHierarchy(api_.object_get_class(instance), fieldName);
    if (!field) { LogMissingField(instance, fieldName); return false; }
    api_.field_get_value(instance, field, out);
    return true;
}

bool Il2CppRuntime::SetValueField(void* instance, const char* fieldName, const void* value, std::size_t) const {
    if (!instance || !fieldName || !value || !api_.object_get_class || !api_.field_set_value) return false;
    void* field = FindFieldInHierarchy(api_.object_get_class(instance), fieldName);
    if (!field) { LogMissingField(instance, fieldName); return false; }
    api_.field_set_value(instance, field, const_cast<void*>(value));
    return true;
}

bool Il2CppRuntime::GetStaticValueField(const char* image, const char* namespc, const char* type,
                                       const char* fieldName, void* out, std::size_t) const {
    void* klass = FindClass(image, namespc, type);
    if (!klass || !out || !api_.class_get_field_from_name || !api_.field_static_get_value) return false;
    void* field = FindFieldInHierarchy(klass, fieldName);
    // DestroyableSingleton<T> (HudManager, RoleManager, MapBehaviour...) keeps its instance in "_instance".
    if (!field && fieldName && std::strcmp(fieldName, "Instance") == 0) field = FindFieldInHierarchy(klass, "_instance");
    if (!field) return false;
    api_.field_static_get_value(field, out);
    return true;
}

void* Il2CppRuntime::GetStaticObjectField(const char* image, const char* namespc, const char* type,
                                              const char* fieldName) const {
    void* value = nullptr;
    return GetStaticValueField(image, namespc, type, fieldName, &value, sizeof(value)) ? value : nullptr;
}

bool Il2CppRuntime::SetStaticValueField(const char* image, const char* namespc, const char* type,
                                       const char* fieldName, const void* value, std::size_t) const {
    void* klass = FindClass(image, namespc, type);
    if (!klass || !value || !api_.class_get_field_from_name || !api_.field_static_set_value) return false;
    void* field = FindFieldInHierarchy(klass, fieldName);
    if (!field) return false;
    api_.field_static_set_value(field, const_cast<void*>(value));
    return true;
}

bool Il2CppRuntime::InvokeBool(void* instance, const char* methodName, bool& out) const {
    void* boxed = InvokeByName(instance, methodName, 0);
    if (!boxed || !api_.object_unbox) return false;
    out = *static_cast<bool*>(api_.object_unbox(boxed)); return true;
}
bool Il2CppRuntime::InvokeInt(void* instance, const char* methodName, std::int32_t& out) const {
    void* boxed = InvokeByName(instance, methodName, 0);
    if (!boxed || !api_.object_unbox) return false;
    out = *static_cast<std::int32_t*>(api_.object_unbox(boxed)); return true;
}
bool Il2CppRuntime::InvokeByte(void* instance, const char* methodName, std::uint8_t& out) const {
    void* boxed = InvokeByName(instance, methodName, 0);
    if (!boxed || !api_.object_unbox) return false;
    out = *static_cast<std::uint8_t*>(api_.object_unbox(boxed)); return true;
}
bool Il2CppRuntime::InvokeFloat(void* instance, const char* methodName, float& out) const {
    void* boxed = InvokeByName(instance, methodName, 0);
    if (!boxed || !api_.object_unbox) return false;
    out = *static_cast<float*>(api_.object_unbox(boxed)); return true;
}

std::wstring Il2CppRuntime::ReadString(void* value) const {
    if (!value || !api_.string_length || !api_.string_chars) return {};
    const auto length = api_.string_length(value);
    const auto chars = api_.string_chars(value);
    return length > 0 && chars ? std::wstring(chars, chars + length) : std::wstring{};
}
void* Il2CppRuntime::NewString(const std::wstring& value) const {
    return api_.string_new_utf16 ? api_.string_new_utf16(value.data(), static_cast<std::int32_t>(value.size())) : nullptr;
}

std::uintptr_t Il2CppRuntime::ArrayLengthOf(void* array) const {
    return array && api_.array_length ? api_.array_length(array) : 0;
}

void* Il2CppRuntime::TypeObjectForClass(const char* image, const char* namespc, const char* type) const {
    if (!api_.class_get_type || !api_.type_get_object) return nullptr;
    void* klass = FindClass(image, namespc, type);
    const void* il2cppType = klass ? api_.class_get_type(klass) : nullptr;
    return il2cppType ? api_.type_get_object(il2cppType) : nullptr;
}

void* MethodPointerHooks::AllocNear(std::uintptr_t target, std::size_t bytes) {
    constexpr std::uintptr_t kRange = 0x70000000;   // stay well inside +/-2 GB for rel32 reach
    constexpr std::size_t kPool = 0x10000;
    for (auto& pool : pools_) {
        const std::uintptr_t d = pool.base > target ? pool.base - target : target - pool.base;
        if (d < kRange && pool.used + bytes <= pool.size) {
            void* result = reinterpret_cast<void*>(pool.base + pool.used);
            pool.used += (bytes + 15) & ~static_cast<std::size_t>(15);
            return result;
        }
    }
    SYSTEM_INFO si{}; GetSystemInfo(&si);
    const std::uintptr_t gran = si.dwAllocationGranularity ? si.dwAllocationGranularity : 0x10000;
    const std::uintptr_t lo = target > kRange ? target - kRange : 0x10000;
    const std::uintptr_t hi = target + kRange;
    void* block = nullptr;
    // Search upward then downward through free regions nearest to the target.
    for (std::uintptr_t addr = target; !block && addr < hi;) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof(mbi))) break;
        const std::uintptr_t end = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (mbi.State == MEM_FREE) {
            const std::uintptr_t start = (addr + gran - 1) & ~(gran - 1);
            if (start + kPool <= end && start + kPool < hi)
                block = VirtualAlloc(reinterpret_cast<void*>(start), kPool, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        }
        if (end <= addr) break;
        addr = end;
    }
    for (std::uintptr_t addr = target; !block && addr > lo;) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof(mbi))) break;
        const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
        if (mbi.State == MEM_FREE) {
            const std::uintptr_t regionEnd = base + mbi.RegionSize;
            const std::uintptr_t start = (std::min(regionEnd, target) - kPool) & ~(gran - 1);
            if (start >= base && start >= lo)
                block = VirtualAlloc(reinterpret_cast<void*>(start), kPool, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        }
        if (base == 0) break;
        addr = base - 1;
    }
    if (!block) return nullptr;
    Pool pool{reinterpret_cast<std::uintptr_t>(block), (bytes + 15) & ~static_cast<std::size_t>(15), kPool};
    pools_.push_back(pool);
    return block;
}

bool MethodPointerHooks::Install(const void* methodInfo, void* detour, void** original, std::string& error) {
    if (!methodInfo || !detour) { error = "Null MethodInfo or detour"; return false; }
    if (guard_) {
        const std::string refusal = guard_(methodInfo);
        if (!refusal.empty()) { error = refusal; return false; }
    }
    auto found = records_.find(methodInfo);
    if (found != records_.end()) {
        if (found->second.detour != detour) { error = "A different detour is already registered for this method"; return false; }
        if (original) *original = found->second.trampoline;
        return true;
    }
    auto* target = static_cast<std::uint8_t*>(reinterpret_cast<const MethodInfoPrefix*>(methodInfo)->methodPointer);
    if (!target) { error = "MethodInfo.methodPointer is null"; return false; }
    if (byTarget_.count(target)) {
        error = "native code is shared with an already hooked method (identical code folding)";
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(target, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
        !(mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) {
        error = "method pointer is not committed executable memory";
        return false;
    }

    constexpr std::size_t kSlot = 128, kTrampMax = 96;
    auto* slot = static_cast<std::uint8_t*>(AllocNear(reinterpret_cast<std::uintptr_t>(target), kSlot));
    if (!slot) { error = "could not allocate executable memory within 2 GB of the target"; return false; }
    std::uint8_t* island = slot + kTrampMax;

    std::uint8_t tramp[kTrampMax]{};
    std::size_t stolen = 0, trampLen = 0; const char* why = "";
    if (!x64::BuildTrampoline(target, reinterpret_cast<std::uintptr_t>(target), reinterpret_cast<std::uintptr_t>(slot), 5,
                              tramp, sizeof(tramp), stolen, trampLen, why)) {
        error = std::string("cannot relocate function prologue: ") + why;
        return false;
    }
    const std::int64_t rel = reinterpret_cast<std::intptr_t>(island) - reinterpret_cast<std::intptr_t>(target + 5);
    if (!x64::FitsInt32(rel)) { error = "jump island is out of rel32 range"; return false; }

    std::memcpy(slot, tramp, trampLen);
    const std::uint8_t absJmp[6] = {0xFF, 0x25, 0, 0, 0, 0};
    std::memcpy(island, absJmp, 6);
    std::memcpy(island + 6, &detour, 8);
    FlushInstructionCache(GetCurrentProcess(), slot, kSlot);

    DWORD oldProtect{};
    if (!VirtualProtect(target, 16, PAGE_EXECUTE_READWRITE, &oldProtect)) {
        error = "VirtualProtect could not make the method code writable";
        return false;
    }
    Record record{};
    record.target = target; record.trampoline = slot; record.detour = detour;
    std::memcpy(record.saved, target, 8);
    std::memcpy(record.patched, target, 8);
    record.patched[0] = 0xE9;
    const std::int32_t rel32 = static_cast<std::int32_t>(rel);
    std::memcpy(record.patched + 1, &rel32, 4);
    LONG64 expected{}, desired{};
    std::memcpy(&expected, record.saved, 8); std::memcpy(&desired, record.patched, 8);
    // One 8-byte compare-exchange so no thread can observe a half-written jump.
    const LONG64 previous = InterlockedCompareExchange64(reinterpret_cast<volatile LONG64*>(target), desired, expected);
    DWORD ignored{};
    VirtualProtect(target, 16, oldProtect, &ignored);
    FlushInstructionCache(GetCurrentProcess(), target, 16);
    if (previous != expected) { error = "method code changed during hook installation"; return false; }

    records_.emplace(methodInfo, record);
    byTarget_.emplace(target, methodInfo);
    if (original) *original = slot;
    return true;
}

bool MethodPointerHooks::Remove(const void* methodInfo, std::string& error) {
    auto it = records_.find(methodInfo);
    if (it == records_.end()) return true;
    Record& r = it->second;
    DWORD oldProtect{};
    if (!VirtualProtect(r.target, 16, PAGE_EXECUTE_READWRITE, &oldProtect)) {
        error = "VirtualProtect failed while restoring method code"; return false;
    }
    LONG64 expected{}, desired{};
    std::memcpy(&expected, r.patched, 8); std::memcpy(&desired, r.saved, 8);
    const LONG64 previous = InterlockedCompareExchange64(reinterpret_cast<volatile LONG64*>(r.target), desired, expected);
    DWORD ignored{};
    VirtualProtect(r.target, 16, oldProtect, &ignored);
    FlushInstructionCache(GetCurrentProcess(), r.target, 16);
    if (previous != expected) { error = "Method code was modified by another hook; refusing to overwrite it"; return false; }
    byTarget_.erase(r.target);
    records_.erase(it);
    return true;
}

bool MethodPointerHooks::RemoveAll(std::string& error) {
    std::vector<const void*> keys;
    for (const auto& pair : records_) keys.push_back(pair.first);
    bool ok = true;
    for (const void* key : keys) {
        std::string local;
        if (!Remove(key, local)) { if (!error.empty()) error += "; "; error += local; ok = false; }
    }
    return ok;
}
MethodPointerHooks::~MethodPointerHooks() { std::string ignored; RemoveAll(ignored); }

} // namespace hydra
