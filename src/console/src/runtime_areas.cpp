#include "runtime_areas.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>

namespace lt::console {

namespace {

struct Missing {
    const char* area;
    unsigned slot;
    unsigned long long count;
};

std::mutex g_missing_mutex;
std::vector<Missing> g_missing;
std::atomic<std::uint64_t> g_next_token{1};

} // namespace

namespace runtime {

ULONG WINAPI add_ref(const RuntimeObject*)
{
    return 1;
}

void count_missing(const RuntimeObject* object, unsigned slot) noexcept
{
    const char* area = object != nullptr ? object->area : "?";
    const std::lock_guard<std::mutex> lock(g_missing_mutex);
    for (Missing& one : g_missing) {
        if (one.area == area && one.slot == slot) {
            ++one.count;
            return;
        }
    }
    g_missing.push_back(Missing{area, slot, 1});
}

HRESULT put_string(const char* text, std::size_t size, char* buffer, std::size_t* used)
{
    const std::size_t length = std::strlen(text) + 1;
    if (buffer == nullptr || size < length) {
        return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    }
    std::memcpy(buffer, text, length);
    if (used != nullptr) {
        *used = length;
    }
    return S_OK;
}

std::uint64_t token()
{
    return g_next_token.fetch_add(1, std::memory_order_relaxed);
}

} // namespace runtime

std::vector<std::string> runtime_missing_notes()
{
    std::vector<std::string> notes;
    const std::lock_guard<std::mutex> lock(g_missing_mutex);
    for (const Missing& one : g_missing) {
        char text[160];
        std::snprintf(text, sizeof(text), "método sin escribir llamado: %s, posición %#x, %llu veces", one.area,
            one.slot * 8, one.count);
        notes.emplace_back(text);
    }
    return notes;
}

const std::vector<RuntimeInterface>& runtime_interfaces()
{
    static const std::vector<RuntimeInterface> all = [] {
        std::vector<RuntimeInterface> list;
        for (auto area : {&runtime_async_interfaces, &runtime_user_interfaces, &runtime_title_interfaces,
                 &runtime_system_interfaces, &runtime_saves_interfaces, &runtime_store_interfaces}) {
            const std::vector<RuntimeInterface> some = area();
            list.insert(list.end(), some.begin(), some.end());
        }
        return list;
    }();
    return all;
}

namespace {

std::mutex g_title_mutex;
RuntimeTitle g_title;

// El texto de un elemento del manifiesto (`<Nombre>texto</Nombre>`), o vacío.
std::string element(const std::string& text, const char* name)
{
    const std::string open = std::string("<") + name + ">";
    const std::size_t start = text.find(open);
    if (start == std::string::npos) {
        return {};
    }
    const std::size_t first = start + open.size();
    const std::size_t end = text.find('<', first);
    return end == std::string::npos ? std::string() : text.substr(first, end - first);
}

} // namespace

void runtime_reset(const RuntimeOptions& options)
{
    RuntimeTitle title;
    // El manifiesto del juego, junto a su ejecutable.
    std::string manifest;
    {
        std::ifstream file(options.title_folder / L"MicrosoftGame.Config", std::ios::binary);
        manifest.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
    title.id = static_cast<std::uint32_t>(std::strtoul(element(manifest, "TitleId").c_str(), nullptr, 16));
    title.storage_bytes = std::strtoull(element(manifest, "SizeMB").c_str(), nullptr, 10) << 20;
    title.storage_folder = options.storage_folder.wstring();
    title.storage_drive = options.storage_drive;
    title.package_folder = options.title_folder.wstring();
    title.saves_folder = options.saves_folder.wstring();
    title.store_id = element(manifest, "StoreId");
    title.console_name = options.series_x ? "Xbox Series X" : "Xbox Series S";
    const std::lock_guard<std::mutex> lock(g_title_mutex);
    g_title = std::move(title);
}

RuntimeTitle runtime_title()
{
    const std::lock_guard<std::mutex> lock(g_title_mutex);
    return g_title;
}

} // namespace lt::console
