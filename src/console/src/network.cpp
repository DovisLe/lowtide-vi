// Winsock marca como antiguas funciones que el juego importa tal cual.
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#include "lt/console/network.h"

#include <algorithm>
#include <cstring>
#include <mutex>

#include <winsock2.h>
#include <ws2tcpip.h>

#include <windows.h>

#include <winhttp.h>

namespace lt::console {

namespace {

std::mutex g_blocked_mutex;
std::vector<std::string> g_blocked;

// Apunta un intento cortado, una vez por destino. Nunca el contenido de lo enviado.
void note_blocked(const char* what, const std::string& destination)
{
    std::string line = std::string(what) + ": " + destination;
    const std::lock_guard<std::mutex> lock(g_blocked_mutex);
    if (g_blocked.size() < 256 && std::find(g_blocked.begin(), g_blocked.end(), line) == g_blocked.end()) {
        g_blocked.push_back(std::move(line));
    }
}

enum class Reach : std::uint8_t { loopback, any, elsewhere, unknown };

std::string show(const in_addr& address)
{
    char text[INET_ADDRSTRLEN] = "";
    inet_ntop(AF_INET, &address, text, sizeof(text));
    return text;
}

std::string show(const in6_addr& address)
{
    char text[INET6_ADDRSTRLEN] = "";
    inet_ntop(AF_INET6, &address, text, sizeof(text));
    return text;
}

Reach reach_of(const in_addr& address)
{
    const std::uint32_t host_order = ntohl(address.s_addr);
    if ((host_order >> 24) == 127) {
        return Reach::loopback;
    }
    return host_order == 0 ? Reach::any : Reach::elsewhere;
}

Reach reach_of(const in6_addr& address)
{
    if (IN6_IS_ADDR_LOOPBACK(&address)) {
        return Reach::loopback;
    }
    if (IN6_IS_ADDR_UNSPECIFIED(&address)) {
        return Reach::any;
    }
    if (IN6_IS_ADDR_V4MAPPED(&address)) {
        in_addr mapped;
        std::memcpy(&mapped, address.s6_addr + 12, sizeof(mapped));
        return reach_of(mapped);
    }
    return Reach::elsewhere;
}

// Adónde apunta una dirección de socket, y cómo escribirla para una persona.
Reach reach_of(const sockaddr* address, int length, std::string& shown)
{
    shown = "no es una dirección IP";
    if (address == nullptr || length < static_cast<int>(sizeof(u_short))) {
        return Reach::unknown;
    }
    if (address->sa_family == AF_INET && length >= static_cast<int>(sizeof(sockaddr_in))) {
        const auto* v4 = reinterpret_cast<const sockaddr_in*>(address);
        shown = show(v4->sin_addr) + ":" + std::to_string(ntohs(v4->sin_port));
        return reach_of(v4->sin_addr);
    }
    if (address->sa_family == AF_INET6 && length >= static_cast<int>(sizeof(sockaddr_in6))) {
        const auto* v6 = reinterpret_cast<const sockaddr_in6*>(address);
        shown = "[" + show(v6->sin6_addr) + "]:" + std::to_string(ntohs(v6->sin6_port));
        return reach_of(v6->sin6_addr);
    }
    return Reach::unknown;
}

bool is_localhost(const std::string& name)
{
    return _stricmp(name.c_str(), "localhost") == 0;
}

// Si `name` es una dirección escrita con números, adónde apunta.
bool literal_reach(std::string name, Reach& reach)
{
    if (name.size() >= 2 && name.front() == '[' && name.back() == ']') {
        name = name.substr(1, name.size() - 2);
    }
    in_addr v4{};
    if (inet_pton(AF_INET, name.c_str(), &v4) == 1) {
        reach = reach_of(v4);
        return true;
    }
    in6_addr v6{};
    if (inet_pton(AF_INET6, name.c_str(), &v6) == 1) {
        reach = reach_of(v6);
        return true;
    }
    return false;
}

// Un nombre al que se puede conectar: este equipo.
bool loopback_name(const std::string& name)
{
    Reach reach = Reach::unknown;
    return is_localhost(name) || (literal_reach(name, reach) && reach == Reach::loopback);
}

// Un nombre que se puede resolver sin preguntar a nadie: vacío, este equipo o números.
bool resolvable(const char* name)
{
    if (name == nullptr || *name == '\0' || is_localhost(name)) {
        return true;
    }
    Reach reach = Reach::unknown;
    if (literal_reach(name, reach)) {
        return true;
    }
    note_blocked("búsqueda de nombre cortada", name);
    WSASetLastError(WSAHOST_NOT_FOUND);
    return false;
}

std::string narrow(const wchar_t* text)
{
    std::string out;
    for (; text != nullptr && *text != 0; ++text) {
        out.push_back(*text < 128 ? static_cast<char>(*text) : '?');
    }
    return out;
}

int WSAAPI own_connect(SOCKET socket, const sockaddr* name, int length)
{
    std::string shown;
    if (reach_of(name, length, shown) != Reach::loopback) {
        note_blocked("conexión cortada", shown);
        WSASetLastError(WSAENETUNREACH);
        return SOCKET_ERROR;
    }
    return connect(socket, name, length);
}

int WSAAPI own_sendto(SOCKET socket, const char* buffer, int length, int flags, const sockaddr* to, int to_length)
{
    // En un socket de conexión el destino se ignora: ya pasó por own_connect.
    int kind = 0;
    int kind_size = sizeof(kind);
    const bool stream = getsockopt(socket, SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&kind), &kind_size) == 0 &&
        kind == SOCK_STREAM;
    std::string shown;
    if (to != nullptr && !stream && reach_of(to, to_length, shown) != Reach::loopback) {
        note_blocked("envío cortado", shown);
        WSASetLastError(WSAENETUNREACH);
        return SOCKET_ERROR;
    }
    return sendto(socket, buffer, length, flags, to, to_length);
}

int WSAAPI own_bind(SOCKET socket, const sockaddr* name, int length)
{
    std::string shown;
    switch (reach_of(name, length, shown)) {
    case Reach::loopback:
        return bind(socket, name, length);
    case Reach::any: {
        // Escuchar en todas las interfaces dejaría entrar a otras máquinas: se queda en
        // este equipo.
        note_blocked("escucha reducida a este equipo", shown);
        sockaddr_storage local{};
        std::memcpy(&local, name, std::min<std::size_t>(static_cast<std::size_t>(length), sizeof(local)));
        if (name->sa_family == AF_INET) {
            reinterpret_cast<sockaddr_in*>(&local)->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        } else {
            reinterpret_cast<sockaddr_in6*>(&local)->sin6_addr = in6addr_loopback;
        }
        return bind(socket, reinterpret_cast<const sockaddr*>(&local), length);
    }
    default:
        note_blocked("escucha cortada", shown);
        WSASetLastError(WSAEADDRNOTAVAIL);
        return SOCKET_ERROR;
    }
}

int WSAAPI own_getaddrinfo(const char* node, const char* service, const addrinfo* hints, addrinfo** result)
{
    if (!resolvable(node)) {
        if (result != nullptr) {
            *result = nullptr;
        }
        return WSAHOST_NOT_FOUND;
    }
    return getaddrinfo(node, service, hints, result);
}

hostent* WSAAPI own_gethostbyname(const char* name)
{
    return resolvable(name) ? gethostbyname(name) : nullptr;
}

HINTERNET WINAPI own_WinHttpConnect(HINTERNET session, const wchar_t* server, INTERNET_PORT port, DWORD reserved)
{
    const std::string name = narrow(server);
    if (server != nullptr && !loopback_name(name)) {
        note_blocked("conexión HTTP cortada", name + ":" + std::to_string(port));
        SetLastError(ERROR_WINHTTP_CANNOT_CONNECT);
        return nullptr;
    }
    return WinHttpConnect(session, server, port, reserved);
}

// Las sesiones nunca usan un intermediario: solo se alcanza este equipo, y un
// intermediario (dado a mano o encontrado solo) sacaría la petición fuera.
HINTERNET WINAPI own_WinHttpOpen(const wchar_t* agent, DWORD access, const wchar_t*, const wchar_t*, DWORD flags)
{
    if (access != WINHTTP_ACCESS_TYPE_NO_PROXY) {
        note_blocked("intermediario HTTP ignorado", "tipo de acceso " + std::to_string(access));
    }
    return WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, flags);
}

BOOL WINAPI own_WinHttpSetOption(HINTERNET handle, DWORD option, void* buffer, DWORD length)
{
    if (option == WINHTTP_OPTION_PROXY) {
        note_blocked("intermediario HTTP ignorado", "WINHTTP_OPTION_PROXY");
        return TRUE; // se acepta y no se usa
    }
    return WinHttpSetOption(handle, option, buffer, length);
}

} // namespace

std::vector<loader::OwnExport> network_exports()
{
    std::vector<loader::OwnExport> out;
    // Winsock se importa por nombre o por número de orden, según quién lo enlace.
    const auto socket_function = [&](const char* name, const char* ordinal, auto function) {
        out.push_back(loader::OwnExport{"ws2_32.dll", name, reinterpret_cast<void*>(function)});
        out.push_back(loader::OwnExport{"ws2_32.dll", ordinal, reinterpret_cast<void*>(function)});
    };
    socket_function("bind", "#2", &own_bind);
    socket_function("connect", "#4", &own_connect);
    socket_function("sendto", "#20", &own_sendto);
    socket_function("gethostbyname", "#52", &own_gethostbyname);
    out.push_back(loader::OwnExport{"ws2_32.dll", "getaddrinfo", reinterpret_cast<void*>(&own_getaddrinfo)});
    out.push_back(loader::OwnExport{"winhttp.dll", "WinHttpConnect", reinterpret_cast<void*>(&own_WinHttpConnect)});
    out.push_back(loader::OwnExport{"winhttp.dll", "WinHttpOpen", reinterpret_cast<void*>(&own_WinHttpOpen)});
    out.push_back(loader::OwnExport{"winhttp.dll", "WinHttpSetOption", reinterpret_cast<void*>(&own_WinHttpSetOption)});
    return out;
}

std::vector<loader::ImportRule> network_rules()
{
    // Funciones que no sacan nada de la máquina por sí solas: crear y cerrar sockets,
    // leer, escribir en una conexión que ya pasó la vigilancia, consultar y convertir.
    struct Known {
        const char* name;
        const char* ordinal;
    };
    static constexpr Known sockets[] = {
        {"accept", "#1"},      {"closesocket", "#3"},     {"getpeername", "#5"},      {"getsockname", "#6"},
        {"getsockopt", "#7"},  {"htonl", "#8"},           {"htons", "#9"},            {"ioctlsocket", "#10"},
        {"inet_addr", "#11"},  {"inet_ntoa", "#12"},      {"listen", "#13"},          {"ntohl", "#14"},
        {"ntohs", "#15"},      {"recv", "#16"},           {"recvfrom", "#17"},        {"select", "#18"},
        {"send", "#19"},       {"setsockopt", "#21"},     {"shutdown", "#22"},        {"socket", "#23"},
        {"gethostname", "#57"}, {"WSAGetLastError", "#111"}, {"WSASetLastError", "#112"}, {"WSAStartup", "#115"},
        {"WSACleanup", "#116"}, {"__WSAFDIsSet", "#151"},
    };
    static constexpr const char* http[] = {
        "WinHttpAddRequestHeaders", "WinHttpCloseHandle", "WinHttpCrackUrl", "WinHttpOpenRequest",
        "WinHttpQueryDataAvailable", "WinHttpQueryHeaders", "WinHttpQueryOption", "WinHttpReadData",
        "WinHttpReceiveResponse", "WinHttpSendRequest", "WinHttpSetStatusCallback", "WinHttpSetTimeouts",
        "WinHttpWriteData",
    };
    std::vector<loader::ImportRule> rules;
    for (const Known& known : sockets) {
        rules.push_back(loader::ImportRule{"ws2_32.dll", known.name, loader::ImportClass::windows});
        rules.push_back(loader::ImportRule{"ws2_32.dll", known.ordinal, loader::ImportClass::windows});
    }
    rules.push_back(loader::ImportRule{"ws2_32.dll", "freeaddrinfo", loader::ImportClass::windows});
    for (const char* name : http) {
        rules.push_back(loader::ImportRule{"winhttp.dll", name, loader::ImportClass::windows});
    }
    // El almacén de certificados de este equipo: lo consulta la biblioteca HTTP del
    // juego, y es solo lectura local.
    rules.push_back(loader::ImportRule{"crypt32.dll", "", loader::ImportClass::windows});
    return rules;
}

std::vector<std::string> network_blocked()
{
    const std::lock_guard<std::mutex> lock(g_blocked_mutex);
    return g_blocked;
}

} // namespace lt::console
