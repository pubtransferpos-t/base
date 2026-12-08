#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>
#include <unordered_map>
#include <functional>

namespace hydra {

struct MethodInfoPrefix { void* methodPointer; };

class Il2CppRuntime {
public:
    using DomainGet = void* (__cdecl*)();
    using DomainGetAssemblies = void** (__cdecl*)(void*, std::size_t*);
    using AssemblyGetImage = void* (__cdecl*)(void*);
    using ImageGetName = const char* (__cdecl*)(const void*);
    using ClassFromName = void* (__cdecl*)(const void*, const char*, const char*);
    using ClassGetMethods = const void* (__cdecl*)(void*, void**);
    using MethodGetToken = std::uint32_t (__cdecl*)(const void*);
    using MethodGetName = const char* (__cdecl*)(const void*);
    using MethodGetParamCount = std::uint32_t (__cdecl*)(const void*);
    using ClassGetFieldFromName = void* (__cdecl*)(void*, const char*);
    using FieldGetValue = void (__cdecl*)(void*, void*, void*);
    using FieldSetValue = void (__cdecl*)(void*, void*, void*);
    using FieldStaticGetValue = void (__cdecl*)(void*, void*);
    using FieldStaticSetValue = void (__cdecl*)(void*, void*);
    using RuntimeInvoke = void* (__cdecl*)(const void*, void*, void**, void**);
    using ObjectGetClass = void* (__cdecl*)(void*);
    using ObjectUnbox = void* (__cdecl*)(void*);
    using StringNewUtf16 = void* (__cdecl*)(const wchar_t*, std::int32_t);
    using StringLength = std::int32_t (__cdecl*)(void*);
    using StringChars = const wchar_t* (__cdecl*)(void*);
    using ThreadCurrent = void* (__cdecl*)();
    using ThreadAttach = void* (__cdecl*)(void*);
    using ClassGetMethodFromName = const void* (__cdecl*)(void*, const char*, int);
    using ClassGetParent = void* (__cdecl*)(void*);
    using ArrayLength = std::uintptr_t (__cdecl*)(void*);
    using ClassGetType = const void* (__cdecl*)(void*);
    using TypeGetObject = void* (__cdecl*)(const void*);
    using ObjectNew = void* (__cdecl*)(void*);
    using MethodGetParam = const void* (__cdecl*)(const void*, std::uint32_t);
    using TypeGetName = char* (__cdecl*)(const void*);
    using ClassGetName = const char* (__cdecl*)(void*);
    using ClassGetNestedTypes = void* (__cdecl*)(void*, void**);
    using ImageGetClassCount = std::uint32_t (__cdecl*)(void*);
    using ImageGetClass = void* (__cdecl*)(void*, std::uint32_t);

    struct Api {
        DomainGet domain_get{};
        DomainGetAssemblies domain_get_assemblies{};
        AssemblyGetImage assembly_get_image{};
        ImageGetName image_get_name{};
        ClassFromName class_from_name{};
        ClassGetMethods class_get_methods{};
        MethodGetToken method_get_token{};
        MethodGetName method_get_name{};
        MethodGetParamCount method_get_param_count{};
        ClassGetFieldFromName class_get_field_from_name{};
        FieldGetValue field_get_value{};
        FieldSetValue field_set_value{};
        FieldStaticGetValue field_static_get_value{};
        FieldStaticSetValue field_static_set_value{};
        RuntimeInvoke runtime_invoke{};
        ObjectGetClass object_get_class{};
        ObjectUnbox object_unbox{};
        StringNewUtf16 string_new_utf16{};
        StringLength string_length{};
        StringChars string_chars{};
        ThreadCurrent thread_current{};
        ThreadAttach thread_attach{};
        ClassGetMethodFromName class_get_method_from_name{};
        ClassGetParent class_get_parent{};
        ArrayLength array_length{};
        ClassGetType class_get_type{};
        TypeGetObject type_get_object{};
        ImageGetClassCount image_get_class_count{};
        ObjectNew object_new{};
        ClassGetNestedTypes class_get_nested_types{};   // optional (nested enum lookup)
        MethodGetParam method_get_param{};
        TypeGetName type_get_name{};
        ClassGetName class_get_name{};   // optional: only used for the shared-code safety check
        ImageGetClass image_get_class{};              // optional
    };

    bool Attach(HMODULE gameAssembly, std::string& error);
    bool EnsureCurrentThreadAttached(std::string& error) const;
    bool IsReady() const noexcept;
    void* FindClass(const char* image, const char* namespc, const char* type) const;
    const void* FindMethod(void* klass, std::uint32_t token, const char* name,
                           std::uint8_t parameterCount) const;
    const void* FindMethodByName(void* klass, const char* name, int parameterCount) const;
    const void* FindMethodByNameQuiet(void* klass, const char* name, int parameterCount) const;
    // Name + arity lookup restricted to the class itself (no parent walk); null if absent or ambiguous.
    const void* FindMethodInClass(void* klass, const char* name, int parameterCount) const;
    // Same, but disambiguates same-arity overloads by the managed type name of one parameter
    // (for example RpcUpdateSystem(SystemTypes, byte) vs RpcUpdateSystem(SystemTypes, MessageWriter)).
    // Allocates a managed object (constructor NOT run; fields are zeroed). Null if the export is missing.
    void* FindNestedClass(void* klass, const char* nestedName) const;
    bool GetStaticValueFieldOfClass(void* klass, const char* fieldName, void* out) const;
    void* NewObject(void* klass) const { return (klass && api_.object_new) ? api_.object_new(klass) : nullptr; }
    // Invokes an instance method chosen by name, arity and the type name of one parameter (walks base classes).
    void* InvokeTyped(void* instance, const char* name, int arity, std::uint32_t paramIndex,
                      const char* typeNameContains, void** args, std::string* error = nullptr) const;
    const void* FindMethodWithParamType(void* klass, const char* name, int parameterCount,
                                        std::uint32_t paramIndex, const char* typeNameContains) const;
    void* Invoke(const void* method, void* instance, void** args, std::string* error = nullptr) const;
    void* InvokeByName(void* instance, const char* name, int parameterCount,
                       void** args = nullptr, std::string* error = nullptr) const;
    void* GetObjectField(void* instance, const char* fieldName) const;
    bool SetObjectField(void* instance, const char* fieldName, void* value) const;
    bool GetValueField(void* instance, const char* fieldName, void* out, std::size_t size) const;
    bool SetValueField(void* instance, const char* fieldName, const void* value, std::size_t size) const;
    bool GetStaticValueField(const char* image, const char* namespc, const char* type,
                             const char* fieldName, void* out, std::size_t size) const;
    void* GetStaticObjectField(const char* image, const char* namespc, const char* type,
                               const char* fieldName) const;
    bool SetStaticValueField(const char* image, const char* namespc, const char* type,
                             const char* fieldName, const void* value, std::size_t size) const;
    bool InvokeBool(void* instance, const char* methodName, bool& out) const;
    bool InvokeInt(void* instance, const char* methodName, std::int32_t& out) const;
    bool InvokeByte(void* instance, const char* methodName, std::uint8_t& out) const;
    bool InvokeFloat(void* instance, const char* methodName, float& out) const;
    std::wstring ReadString(void* il2cppString) const;
    void* NewString(const std::wstring& value) const;
    std::uintptr_t ArrayLengthOf(void* array) const;
    void* TypeObjectForClass(const char* image, const char* namespc, const char* type) const;
    // Number of OTHER methods (across every loaded assembly) whose compiled code is the very same function.
    // The compiler folds identical tiny methods into one function; hooking such a function would also
    // hook every method folded into it. Returns -1 when the index could not be built.
    int CountCodeSharers(const void* methodInfo) const;
    const Api& Functions() const noexcept { return api_; }
    HMODULE Module() const noexcept { return gameAssembly_; }

private:
    template<class T> bool Resolve(const char* name, T& target, std::string& missing);
    void* FindFieldInHierarchy(void* klass, const char* fieldName) const;
    void LogMissingField(void* instance, const char* fieldName) const;
    Api api_{};
    HMODULE gameAssembly_{};
    mutable bool codeIndexBuilt_{};
    mutable bool codeIndexOk_{};
    mutable std::unordered_map<const void*, int> codeUse_;   // native code address -> number of methods using it
};

// Inline detour backend. IL2CPP code calls managed methods directly (not through MethodInfo.methodPointer),
// so the native function's first bytes are patched with a jump to the detour, and the displaced
// instructions are relocated into a trampoline that `*original` points at.
class MethodPointerHooks {
public:
    struct Record { std::uint8_t* target{}; std::uint8_t saved[8]{}; std::uint8_t patched[8]{}; void* trampoline{}; void* detour{}; };
    bool Install(const void* methodInfo, void* detour, void** original, std::string& error);
    // Optional guard consulted before every install; return a non-empty string to refuse the hook.
    void SetInstallGuard(std::function<std::string(const void*)> guard) { guard_ = std::move(guard); }
    bool Remove(const void* methodInfo, std::string& error);
    bool RemoveAll(std::string& error);
    ~MethodPointerHooks();
private:
    struct Pool { std::uintptr_t base{}; std::size_t used{}; std::size_t size{}; };
    void* AllocNear(std::uintptr_t target, std::size_t bytes);
    std::unordered_map<const void*, Record> records_;
    std::unordered_map<const void*, const void*> byTarget_;
    std::vector<Pool> pools_;
    std::function<std::string(const void*)> guard_;
};

void Log(const std::string& message);
void RotateLogIfLarge();
void LogOnce(const std::string& message);   // logs a given message only the first time it is seen
std::wstring GamePath(const wchar_t* fileName);

} // namespace hydra
