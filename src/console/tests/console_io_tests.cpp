// Pruebas de la red y el mando de consola.
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <winsock2.h>
#include <ws2tcpip.h>

#include <windows.h>

#include <winhttp.h>

#include "check.h"
#include "lt/console/input.h"
#include "lt/console/network.h"
#include "lt/console/system.h"

using namespace lt::console;
using lt::loader::ImportClass;

namespace {

template <typename Function>
Function find_in(const std::vector<lt::loader::OwnExport>& exports, const char* symbol)
{
    for (const lt::loader::OwnExport& own : exports) {
        if (own.symbol == symbol) {
            return reinterpret_cast<Function>(own.function);
        }
    }
    return nullptr;
}

const sockaddr* plain(const sockaddr_in& address)
{
    return reinterpret_cast<const sockaddr*>(&address);
}

void test_network()
{
    std::puts("-- red");
    WSADATA data{};
    LT_CHECK(WSAStartup(MAKEWORD(2, 2), &data) == 0);
    const std::vector<lt::loader::OwnExport> exports = network_exports();
    using ConnectFn = int(WSAAPI*)(SOCKET, const sockaddr*, int);
    using SendToFn = int(WSAAPI*)(SOCKET, const char*, int, int, const sockaddr*, int);
    using LookupFn = int(WSAAPI*)(const char*, const char*, const addrinfo*, addrinfo**);
    using HostFn = hostent*(WSAAPI*)(const char*);
    const auto own_connect = find_in<ConnectFn>(exports, "connect");
    const auto own_bind = find_in<ConnectFn>(exports, "bind");
    const auto own_sendto = find_in<SendToFn>(exports, "sendto");
    const auto own_lookup = find_in<LookupFn>(exports, "getaddrinfo");
    const auto own_host = find_in<HostFn>(exports, "gethostbyname");
    LT_CHECK(own_connect != nullptr && own_bind != nullptr && own_sendto != nullptr && own_lookup != nullptr);
    // El juego las importa por número de orden: tiene que ser la misma función.
    LT_CHECK(find_in<ConnectFn>(exports, "#4") == own_connect);
    LT_CHECK(find_in<ConnectFn>(exports, "#2") == own_bind);

    sockaddr_in outside{};
    outside.sin_family = AF_INET;
    outside.sin_port = htons(80);
    inet_pton(AF_INET, "203.0.113.7", &outside.sin_addr); // rango reservado para ejemplos

    // Conectar fuera falla como falla sin red, sin llegar a intentarlo.
    const SOCKET client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    LT_CHECK(own_connect(client, plain(outside), sizeof(outside)) == SOCKET_ERROR);
    LT_CHECK_EQ(WSAGetLastError(), WSAENETUNREACH);

    // Escuchar en todas las interfaces se queda en este equipo.
    const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in any{};
    any.sin_family = AF_INET;
    LT_CHECK(own_bind(listener, plain(any), sizeof(any)) == 0);
    sockaddr_in bound{};
    int bound_size = sizeof(bound);
    getsockname(listener, reinterpret_cast<sockaddr*>(&bound), &bound_size);
    LT_CHECK_EQ(ntohl(bound.sin_addr.s_addr), std::uint32_t{INADDR_LOOPBACK});
    LT_CHECK(listen(listener, 1) == 0);
    // Y a este equipo sí se puede conectar.
    LT_CHECK(own_connect(client, plain(bound), sizeof(bound)) == 0);

    // Escuchar en una dirección que no es de este equipo no se permite.
    const SOCKET other = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    outside.sin_port = 0;
    LT_CHECK(own_bind(other, plain(outside), sizeof(outside)) == SOCKET_ERROR);
    LT_CHECK_EQ(WSAGetLastError(), WSAEADDRNOTAVAIL);

    // Envíos sueltos: fuera no, a este equipo sí.
    const SOCKET datagram = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    outside.sin_port = htons(9);
    LT_CHECK(own_sendto(datagram, "x", 1, 0, plain(outside), sizeof(outside)) == SOCKET_ERROR);
    LT_CHECK_EQ(WSAGetLastError(), WSAENETUNREACH);
    bound.sin_port = htons(9);
    LT_CHECK(own_sendto(datagram, "x", 1, 0, plain(bound), sizeof(bound)) == 1);

    // Nombres: solo este equipo y las direcciones escritas con números.
    addrinfo* found = reinterpret_cast<addrinfo*>(std::uintptr_t{1});
    LT_CHECK_EQ(own_lookup("un-servidor.example", "80", nullptr, &found), WSAHOST_NOT_FOUND);
    LT_CHECK(found == nullptr);
    LT_CHECK(own_lookup("localhost", "80", nullptr, &found) == 0 && found != nullptr);
    freeaddrinfo(found);
    LT_CHECK(own_lookup("203.0.113.7", "80", nullptr, &found) == 0);
    freeaddrinfo(found);
    LT_CHECK(own_host("un-servidor.example") == nullptr);
    LT_CHECK(own_host("localhost") != nullptr);
    closesocket(client);
    closesocket(listener);
    closesocket(other);
    closesocket(datagram);

    // HTTP: sin intermediarios y solo a este equipo.
    using OpenFn = HINTERNET(WINAPI*)(const wchar_t*, DWORD, const wchar_t*, const wchar_t*, DWORD);
    using HttpConnectFn = HINTERNET(WINAPI*)(HINTERNET, const wchar_t*, INTERNET_PORT, DWORD);
    using SetOptionFn = BOOL(WINAPI*)(HINTERNET, DWORD, void*, DWORD);
    const HINTERNET session = find_in<OpenFn>(exports, "WinHttpOpen")(L"prueba", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        L"intermediario.example:8080", nullptr, 0);
    LT_CHECK(session != nullptr);
    const auto http_connect = find_in<HttpConnectFn>(exports, "WinHttpConnect");
    LT_CHECK(http_connect(session, L"un-servidor.example", 443, 0) == nullptr);
    LT_CHECK_EQ(GetLastError(), DWORD{ERROR_WINHTTP_CANNOT_CONNECT});
    const HINTERNET local = http_connect(session, L"localhost", 80, 0);
    LT_CHECK(local != nullptr);
    WINHTTP_PROXY_INFO proxy{};
    LT_CHECK(find_in<SetOptionFn>(exports, "WinHttpSetOption")(session, WINHTTP_OPTION_PROXY, &proxy, sizeof(proxy)));
    WinHttpCloseHandle(local);
    WinHttpCloseHandle(session);

    // Queda apuntado adónde quiso ir, una vez por destino.
    bool noted = false;
    for (const std::string& entry : network_blocked()) {
        noted = noted || lt_test::contains(entry, "203.0.113.7:80");
    }
    LT_CHECK(noted);

    // Las reglas: lista cerrada. Lo conocido va a Windows; lo demás sigue denegado.
    lt::loader::ImportPolicy policy = lt::loader::ImportPolicy::defaults();
    for (lt::loader::ImportRule& rule : network_rules()) {
        policy.add(std::move(rule));
    }
    ImportClass cls = ImportClass::own;
    LT_CHECK(policy.classify("WS2_32.dll", "#115", cls) && cls == ImportClass::windows);
    LT_CHECK(policy.classify("WS2_32.dll", "recv", cls) && cls == ImportClass::windows);
    LT_CHECK(policy.classify("WS2_32.dll", "WSAIoctl", cls) && cls == ImportClass::denied);
    LT_CHECK(policy.classify("WS2_32.dll", "#4", cls) && cls == ImportClass::denied); // solo vale la propia
    LT_CHECK(policy.classify("WINHTTP.dll", "WinHttpReadData", cls) && cls == ImportClass::windows);
    LT_CHECK(policy.classify("WINHTTP.dll", "WinHttpGetProxyForUrl", cls) && cls == ImportClass::denied);
    LT_CHECK(policy.classify("CRYPT32.dll", "CertCloseStore", cls) && cls == ImportClass::windows);
    WSACleanup();
}

// Una entrada de mentira: lo que la prueba diga que está pulsado.
class FakeInput final : public InputSource {
public:
    std::optional<PadState> pads[4];
    std::vector<KeyState> held;
    int rumbles = 0;
    std::uint16_t last_low = 0;

    std::optional<PadState> pad(int slot) override { return pads[slot]; }
    std::vector<KeyState> keys() override { return held; }
    void rumble(int, std::uint16_t low, std::uint16_t) override
    {
        ++rumbles;
        last_low = low;
    }
    void press(std::uint8_t key)
    {
        KeyState state;
        state.virtual_key = key;
        held.push_back(state);
    }
};

struct Seen {
    int calls = 0;
    const void* device = nullptr;
    std::uint32_t current = 0;
    std::uint32_t previous = 0;
};

void WINAPI on_device(std::uint64_t, void* context, const void* device, std::uint64_t, std::uint32_t current,
    std::uint32_t previous)
{
    Seen& seen = *static_cast<Seen*>(context);
    ++seen.calls;
    seen.device = device;
    seen.current = current;
    seen.previous = previous;
}

template <typename Function>
Function method(void* object, int index)
{
    return reinterpret_cast<Function>((*static_cast<void***>(object))[index]);
}

void test_input()
{
    std::puts("-- mando");
    using CreateFn = HRESULT(WINAPI*)(void**);
    const std::vector<lt::loader::OwnExport> exports = input_exports();
    const auto create = find_in<CreateFn>(exports, "#1");
    LT_CHECK(create != nullptr && find_in<CreateFn>(exports, "GameInputCreate") == create);
    LT_CHECK(create(nullptr) == E_INVALIDARG);

    auto owned = std::make_unique<FakeInput>();
    FakeInput& fake = *owned;
    input_reset(std::move(owned), false);
    void* input = nullptr; // un objeto es un puntero a su tabla de funciones
    LT_CHECK(create(&input) == S_OK && input != nullptr);
    if (input == nullptr) {
        return;
    }
    constexpr std::uint32_t gamepad = 1u << 18;
    constexpr std::uint32_t keyboard = 0x10;
    const HRESULT reading_not_found = static_cast<HRESULT>(0x838A0003u);

    using TimestampFn = std::uint64_t(WINAPI*)(void*);
    using ReadingFn = HRESULT(WINAPI*)(void*, std::uint32_t, const void*, void**);
    using RelativeFn = HRESULT(WINAPI*)(void*, const void*, std::uint32_t, const void*, void**);
    using RegisterDeviceFn = HRESULT(WINAPI*)(void*, const void*, std::uint32_t, std::uint32_t, std::uint32_t, void*,
        void (WINAPI*)(std::uint64_t, void*, const void*, std::uint64_t, std::uint32_t, std::uint32_t), std::uint64_t*);
    using RegisterFn = HRESULT(WINAPI*)(void*, void*, void*, void*, std::uint64_t*);
    using FindIdFn = HRESULT(WINAPI*)(void*, const std::uint8_t*, void**);
    using UnregisterFn = bool(WINAPI*)(void*, std::uint64_t, std::uint64_t);
    const std::uint64_t before = method<TimestampFn>(input, 3)(input);
    Sleep(2);
    LT_CHECK(method<TimestampFn>(input, 3)(input) >= before + 1000); // cuenta microsegundos

    // Los dispositivos que ya están se cuentan al apuntarse, antes de volver.
    Seen pads_seen;
    Seen keys_seen;
    std::uint64_t pad_token = 0;
    std::uint64_t key_token = 0;
    const auto register_device = method<RegisterDeviceFn>(input, 9);
    LT_CHECK(register_device(input, nullptr, gamepad, 3, 2, &pads_seen, &on_device, &pad_token) == S_OK);
    LT_CHECK(register_device(input, nullptr, keyboard, 3, 2, &keys_seen, &on_device, &key_token) == S_OK);
    LT_CHECK_EQ(pads_seen.calls, 1); // un solo mando, aunque no haya ninguno de verdad
    LT_CHECK_EQ(pads_seen.current, 3u);
    LT_CHECK_EQ(keys_seen.calls, 1);
    LT_CHECK(pads_seen.device != nullptr && keys_seen.device != nullptr && pads_seen.device != keys_seen.device);
    void* pad_device = const_cast<void*>(pads_seen.device);

    // El dispositivo: su identificador en +0x20, conectado, y se le encuentra por él.
    using InfoFn = const std::uint8_t*(WINAPI*)(void*);
    using StatusFn = std::uint32_t(WINAPI*)(void*);
    const std::uint8_t* info = method<InfoFn>(pad_device, 3)(pad_device);
    LT_CHECK_EQ(method<StatusFn>(pad_device, 4)(pad_device), 3u);
    void* found = nullptr;
    LT_CHECK(method<FindIdFn>(input, 16)(input, info + 0x20, &found) == S_OK && found == pad_device);
    std::uint8_t unknown[32] = {};
    LT_CHECK(method<FindIdFn>(input, 16)(input, unknown, &found) == static_cast<HRESULT>(0x838A0002u));

    // Una lectura de mando sin nada pulsado.
    using KindFn = std::uint32_t(WINAPI*)(void*);
    using SequenceFn = std::uint64_t(WINAPI*)(void*, std::uint32_t);
    using PadFn = bool(WINAPI*)(void*, PadState*);
    using ReleaseFn = ULONG(WINAPI*)(void*);
    void* first = nullptr;
    LT_CHECK(method<ReadingFn>(input, 4)(input, gamepad, pad_device, &first) == S_OK && first != nullptr);
    PadState state;
    LT_CHECK(method<PadFn>(first, 22)(first, &state));
    LT_CHECK_EQ(state.buttons, 0u);
    LT_CHECK_EQ(method<KindFn>(first, 3)(first), gamepad);
    const std::uint64_t first_sequence = method<SequenceFn>(first, 4)(first, gamepad);

    // Intro es A; W empuja el stick izquierdo hacia arriba. Una lectura nueva.
    fake.press(VK_RETURN);
    fake.press('W');
    input_poll();
    void* second = nullptr;
    LT_CHECK(method<ReadingFn>(input, 4)(input, gamepad, nullptr, &second) == S_OK);
    LT_CHECK(method<PadFn>(second, 22)(second, &state));
    LT_CHECK_EQ(state.buttons, pad_button::a);
    LT_CHECK(state.left_y == 1.0f && state.left_x == 0.0f);
    LT_CHECK_EQ(method<SequenceFn>(second, 4)(second, gamepad), first_sequence + 1);
    void* back = nullptr;
    LT_CHECK(method<RelativeFn>(input, 6)(input, second, gamepad, nullptr, &back) == S_OK && back == first);
    void* after = nullptr;
    LT_CHECK(method<RelativeFn>(input, 5)(input, second, gamepad, nullptr, &after) == reading_not_found);
    LT_CHECK(after == nullptr);

    // Sin cambios no hay lectura nueva.
    input_poll();
    void* same = nullptr;
    LT_CHECK(method<ReadingFn>(input, 4)(input, gamepad, pad_device, &same) == S_OK && same == second);

    // El teclado: sus teclas, con su tecla virtual.
    using CountFn = std::uint32_t(WINAPI*)(void*);
    using KeysFn = std::uint32_t(WINAPI*)(void*, std::uint32_t, KeyState*);
    void* keys = nullptr;
    LT_CHECK(method<ReadingFn>(input, 4)(input, keyboard, nullptr, &keys) == S_OK);
    LT_CHECK_EQ(method<CountFn>(keys, 14)(keys), 2u);
    KeyState out[4] = {};
    LT_CHECK_EQ(method<KeysFn>(keys, 15)(keys, 4, out), 2u);
    LT_CHECK_EQ(out[0].virtual_key, std::uint8_t{VK_RETURN});
    LT_CHECK(!method<PadFn>(keys, 22)(keys, &state)); // no es de mando

    // Un mando de verdad se junta con el de teclado: sigue siendo uno, y nadie se va.
    PadState real;
    real.buttons = pad_button::x;
    real.left_x = -0.5f;
    fake.pads[1] = real;
    fake.held.clear();
    input_poll();
    void* merged = nullptr;
    LT_CHECK(method<ReadingFn>(input, 4)(input, gamepad, pad_device, &merged) == S_OK);
    LT_CHECK(method<PadFn>(merged, 22)(merged, &state));
    LT_CHECK_EQ(state.buttons, pad_button::x);
    LT_CHECK(state.left_x == -0.5f);
    LT_CHECK_EQ(pads_seen.calls, 1);

    // La vibración va a los mandos que hay.
    using RumbleFn = void(WINAPI*)(void*, const float*);
    const float levels[4] = {1.0f, 0.5f, 0.0f, 0.0f};
    method<RumbleFn>(pad_device, 10)(pad_device, levels);
    LT_CHECK_EQ(fake.rumbles, 1);
    LT_CHECK_EQ(fake.last_low, std::uint16_t{65535});

    for (void* reading : {first, second, back, same, keys, merged}) {
        method<ReleaseFn>(reading, 2)(reading);
    }

    // Los otros avisos se aceptan, cada uno con su propio resguardo; quitar uno vuelve.
    std::uint64_t guide = 0;
    std::uint64_t layout = 0;
    LT_CHECK(method<RegisterFn>(input, 10)(input, nullptr, nullptr, nullptr, &guide) == S_OK);
    LT_CHECK(method<RegisterFn>(input, 11)(input, nullptr, nullptr, nullptr, &layout) == S_OK);
    LT_CHECK(guide != 0 && layout != 0 && guide != layout);
    LT_CHECK(method<UnregisterFn>(input, 13)(input, pad_token, 0));
    LT_CHECK(method<UnregisterFn>(input, 13)(input, key_token, 0));
    LT_CHECK(input_reading_requests() >= 6);
    LT_CHECK(!input_notes().empty());

    // El guion de teclas.
    LT_CHECK(input_script("150:Enter,190-200:W,3.5:Esc"));
    LT_CHECK(!input_script("150:Pulsar"));
    LT_CHECK(!input_script("Enter"));
    LT_CHECK(input_script(""));
}

void test_system()
{
    std::puts("-- qué consola es");
    using OpenFn = LSTATUS(WINAPI*)(HKEY, const wchar_t*, HKEY*);
    using QueryFn = LSTATUS(WINAPI*)(HKEY, const wchar_t*, DWORD*, DWORD*, BYTE*, DWORD*);
    using CloseFn = LSTATUS(WINAPI*)(HKEY);
    const std::vector<lt::loader::OwnExport> exports = system_exports();
    const auto open = find_in<OpenFn>(exports, "RegOpenKeyW");
    const auto query = find_in<QueryFn>(exports, "RegQueryValueExW");
    const auto close = find_in<CloseFn>(exports, "RegCloseKey");
    LT_CHECK(open != nullptr && query != nullptr && close != nullptr);
    const wchar_t* key_name = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\OEM";

    for (const bool big : {false, true}) {
        system_reset(big ? ConsoleModel::series_x : ConsoleModel::series_s);
        HKEY key = nullptr;
        LT_CHECK(open(HKEY_LOCAL_MACHINE, key_name, &key) == ERROR_SUCCESS && key != nullptr);
        DWORD type = 0;
        DWORD value = 0;
        DWORD size = sizeof(value);
        LT_CHECK(query(key, L"ConsoleMode", nullptr, &type, reinterpret_cast<BYTE*>(&value), &size) == ERROR_SUCCESS);
        LT_CHECK(type == REG_DWORD && size == 4);
        LT_CHECK_EQ(value, DWORD{big ? 0x64u : 0x60u});
        // Como en el registro de verdad: sin búfer dice cuánto hace falta; con poco, que falta.
        size = 0;
        LT_CHECK(query(key, L"consolemode", nullptr, nullptr, nullptr, &size) == ERROR_SUCCESS && size == 4);
        size = 2;
        LT_CHECK(query(key, L"ConsoleMode", nullptr, nullptr, reinterpret_cast<BYTE*>(&value), &size) == ERROR_MORE_DATA);
        LT_CHECK(query(key, L"OtroValor", nullptr, nullptr, nullptr, &size) == ERROR_FILE_NOT_FOUND);
        LT_CHECK(close(key) == ERROR_SUCCESS);
    }
    // Nada más existe: el juego no lee el registro de este equipo.
    HKEY other = reinterpret_cast<HKEY>(std::uintptr_t{1});
    LT_CHECK(open(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", &other) == ERROR_FILE_NOT_FOUND);
    LT_CHECK(other == nullptr);
    LT_CHECK(open(HKEY_CURRENT_USER, key_name, &other) == ERROR_FILE_NOT_FOUND);
    LT_CHECK(close(HKEY_LOCAL_MACHINE) == ERROR_INVALID_HANDLE);
    LT_CHECK(!system_notes().empty());
}

} // namespace

int main()
{
    SetConsoleOutputCP(CP_UTF8);
    setvbuf(stdout, nullptr, _IONBF, 0);
    test_network();
    test_input();
    test_system();
    return lt_test::finish("lt_console_io");
}
