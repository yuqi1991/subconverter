#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#include <sys/types.h>
#endif

#include "handler/interfaces.h"
#include "handler/settings.h"
#include "handler/slots.h"
#include "utils/file.h"
#include "utils/logger.h"
#include "utils/string.h"
#include "utils/system.h"
#include "utils/urlencode.h"

namespace
{

struct SlotEntry
{
    std::string id;
    std::string name;
    std::string url;
    long long updated_at = 0;
};

std::mutex g_slots_mutex;
bool g_slots_loaded = false;
std::vector<SlotEntry> g_slots;

std::string getSlotsFilePath()
{
    std::string env_path = getEnv("SLOTS_PATH");
    if (!env_path.empty())
        return env_path;
    return "data/slots.json";
}

void ensureParentDir(const std::string &file_path)
{
    size_t pos = file_path.find_last_of("/\\");
    if (pos == std::string::npos || pos == 0)
        return;

    std::string dir = file_path.substr(0, pos);
    std::string cur;
    for (size_t i = 0; i < dir.size(); ++i)
    {
        cur.push_back(dir[i]);
        if (dir[i] == '/' || dir[i] == '\\' || i + 1 == dir.size())
        {
            if (cur == "/" || cur == "\\" || cur == "." || cur == "..")
                continue;
#ifdef _WIN32
            _mkdir(cur.c_str());
#else
            mkdir(cur.c_str(), 0755);
#endif
        }
    }
}

bool isValidSlotId(const std::string &id)
{
    if (id.empty() || id.size() > 32)
        return false;
    for (unsigned char ch : id)
    {
        if (!std::isalnum(ch) && ch != '-' && ch != '_')
            return false;
    }
    return true;
}

bool isSlotsAuthorized(const Request &request)
{
    if (global.accessToken.empty())
        return true;

    std::string token = getUrlArg(request.argument, "token");
    if (!token.empty() && token == global.accessToken)
        return true;

    auto it = request.headers.find("Authorization");
    if (it != request.headers.end())
    {
        const std::string &val = it->second;
        if (val.size() > 7 && strncasecmp(val.c_str(), "Bearer ", 7) == 0)
        {
            if (val.substr(7) == global.accessToken)
                return true;
        }
    }
    return false;
}

std::string buildSlotUrl(const std::string &id)
{
    std::string prefix = global.managedConfigPrefix;
    while (!prefix.empty() && prefix.back() == '/')
        prefix.pop_back();
    if (!prefix.empty())
        return prefix + "/slot?id=" + id;
    return "/slot?id=" + id;
}

std::string extractQueryString(const std::string &raw_url)
{
    std::string s = trim(raw_url);
    size_t hash_pos = s.find('#');
    if (hash_pos != std::string::npos)
        s = s.substr(0, hash_pos);

    size_t q_pos = s.find('?');
    if (q_pos != std::string::npos)
        return s.substr(q_pos + 1);

    if (s.find("://") == std::string::npos && s.find('=') != std::string::npos)
        return s;

    return "";
}

void parseQueryIntoMap(const std::string &query, string_multimap &out)
{
    size_t start = 0;
    while (start <= query.size())
    {
        size_t amp = query.find('&', start);
        std::string pair = (amp == std::string::npos)
            ? query.substr(start)
            : query.substr(start, amp - start);
        if (!pair.empty())
        {
            size_t eq = pair.find('=');
            if (eq == std::string::npos)
            {
                out.emplace(urlDecode(pair), "");
            }
            else
            {
                out.emplace(urlDecode(pair.substr(0, eq)), urlDecode(pair.substr(eq + 1)));
            }
        }
        if (amp == std::string::npos)
            break;
        start = amp + 1;
    }
}

void loadSlotsLocked()
{
    if (g_slots_loaded)
        return;

    g_slots.clear();
    std::string path = getSlotsFilePath();
    if (!fileExist(path))
    {
        g_slots_loaded = true;
        return;
    }

    std::string content = fileGet(path);
    if (!content.empty())
    {
        rapidjson::Document doc;
        doc.Parse(content.c_str(), content.size());
        if (!doc.HasParseError() && doc.IsObject() && doc.HasMember("slots") && doc["slots"].IsArray())
        {
            const auto &arr = doc["slots"];
            for (rapidjson::SizeType i = 0; i < arr.Size(); ++i)
            {
                const auto &item = arr[i];
                if (!item.IsObject())
                    continue;
                SlotEntry entry;
                if (item.HasMember("id") && item["id"].IsString())
                    entry.id = item["id"].GetString();
                if (!isValidSlotId(entry.id))
                    continue;
                if (item.HasMember("name") && item["name"].IsString())
                    entry.name = item["name"].GetString();
                if (item.HasMember("url") && item["url"].IsString())
                    entry.url = item["url"].GetString();
                if (item.HasMember("updated_at") && item["updated_at"].IsInt64())
                    entry.updated_at = item["updated_at"].GetInt64();
                g_slots.emplace_back(std::move(entry));
            }
        }
        else
        {
            writeLog(0, "Failed to parse slots file: " + path, LOG_LEVEL_WARNING);
        }
    }
    g_slots_loaded = true;
}

bool saveSlotsLocked()
{
    rapidjson::StringBuffer sb;
    rapidjson::Writer<rapidjson::StringBuffer> writer(sb);
    writer.StartObject();
    writer.Key("slots");
    writer.StartArray();
    for (const auto &entry : g_slots)
    {
        writer.StartObject();
        writer.Key("id");
        writer.String(entry.id.c_str(), static_cast<rapidjson::SizeType>(entry.id.size()));
        writer.Key("name");
        writer.String(entry.name.c_str(), static_cast<rapidjson::SizeType>(entry.name.size()));
        writer.Key("url");
        writer.String(entry.url.c_str(), static_cast<rapidjson::SizeType>(entry.url.size()));
        writer.Key("updated_at");
        writer.Int64(entry.updated_at);
        writer.EndObject();
    }
    writer.EndArray();
    writer.EndObject();

    std::string path = getSlotsFilePath();
    ensureParentDir(path);
    std::string tmp_path = path + ".tmp";
    const char *data = sb.GetString();
    const size_t len = sb.GetSize();
    std::FILE *fp = std::fopen(tmp_path.c_str(), "wb");
    if (!fp)
    {
        writeLog(0, "Failed to open temp slots file: " + tmp_path, LOG_LEVEL_ERROR);
        return false;
    }
    size_t written = std::fwrite(data, 1, len, fp);
    int close_rc = std::fclose(fp);
    if (written != len || close_rc != 0)
    {
        std::remove(tmp_path.c_str());
        writeLog(0, "Failed to write temp slots file: " + tmp_path, LOG_LEVEL_ERROR);
        return false;
    }
    if (std::rename(tmp_path.c_str(), path.c_str()) != 0)
    {
        std::remove(tmp_path.c_str());
        writeLog(0, "Failed to replace slots file: " + path, LOG_LEVEL_ERROR);
        return false;
    }
    return true;
}

std::string jsonError(const std::string &message)
{
    rapidjson::StringBuffer sb;
    rapidjson::Writer<rapidjson::StringBuffer> writer(sb);
    writer.StartObject();
    writer.Key("error");
    writer.String(message.c_str(), static_cast<rapidjson::SizeType>(message.size()));
    writer.EndObject();
    return sb.GetString();
}

void writeSlotJson(rapidjson::Writer<rapidjson::StringBuffer> &writer, const SlotEntry &entry)
{
    std::string slot_url = buildSlotUrl(entry.id);
    writer.StartObject();
    writer.Key("id");
    writer.String(entry.id.c_str(), static_cast<rapidjson::SizeType>(entry.id.size()));
    writer.Key("name");
    writer.String(entry.name.c_str(), static_cast<rapidjson::SizeType>(entry.name.size()));
    writer.Key("url");
    writer.String(entry.url.c_str(), static_cast<rapidjson::SizeType>(entry.url.size()));
    writer.Key("slot_url");
    writer.String(slot_url.c_str(), static_cast<rapidjson::SizeType>(slot_url.size()));
    writer.Key("updated_at");
    writer.Int64(entry.updated_at);
    writer.EndObject();
}

} // namespace

std::string getSlotContent(RESPONSE_CALLBACK_ARGS)
{
    std::string id = trim(getUrlArg(request.argument, "id"));
    if (!isValidSlotId(id))
    {
        response.status_code = 400;
        response.content_type = "text/plain;charset=utf-8";
        return "Invalid or missing slot id\n";
    }

    std::string target_url;
    {
        std::lock_guard<std::mutex> lock(g_slots_mutex);
        loadSlotsLocked();
        auto it = std::find_if(g_slots.begin(), g_slots.end(), [&id](const SlotEntry &e) {
            return e.id == id;
        });
        if (it == g_slots.end())
        {
            response.status_code = 404;
            response.content_type = "text/plain;charset=utf-8";
            return "Slot not found\n";
        }
        target_url = it->url;
    }

    std::string query = extractQueryString(target_url);
    if (query.empty())
    {
        response.status_code = 404;
        response.content_type = "text/plain;charset=utf-8";
        return "Slot is empty\n";
    }

    Request sub_req;
    sub_req.method = request.method;
    sub_req.url = "/sub";
    sub_req.headers = request.headers;
    parseQueryIntoMap(query, sub_req.argument);

    response.headers["Cache-Control"] = "no-store";
    return subconverter(sub_req, response);
}

std::string listSlots(RESPONSE_CALLBACK_ARGS)
{
    response.content_type = "application/json;charset=utf-8";
    if (!isSlotsAuthorized(request))
    {
        response.status_code = 403;
        return jsonError("Forbidden");
    }

    std::lock_guard<std::mutex> lock(g_slots_mutex);
    loadSlotsLocked();

    rapidjson::StringBuffer sb;
    rapidjson::Writer<rapidjson::StringBuffer> writer(sb);
    writer.StartObject();
    writer.Key("slots");
    writer.StartArray();
    for (const auto &entry : g_slots)
        writeSlotJson(writer, entry);
    writer.EndArray();
    writer.Key("auth_required");
    writer.Bool(!global.accessToken.empty());
    writer.EndObject();
    return sb.GetString();
}

std::string upsertSlot(RESPONSE_CALLBACK_ARGS)
{
    response.content_type = "application/json;charset=utf-8";
    if (!isSlotsAuthorized(request))
    {
        response.status_code = 403;
        return jsonError("Forbidden");
    }

    rapidjson::Document doc;
    doc.Parse(request.postdata.c_str(), request.postdata.size());
    if (doc.HasParseError() || !doc.IsObject())
    {
        response.status_code = 400;
        return jsonError("Invalid JSON body");
    }

    std::string id = (doc.HasMember("id") && doc["id"].IsString()) ? trim(doc["id"].GetString()) : "";
    if (!isValidSlotId(id))
    {
        response.status_code = 400;
        return jsonError("Slot id must be 1-32 characters using only letters, digits, '-' or '_'");
    }

    std::string name = (doc.HasMember("name") && doc["name"].IsString()) ? trim(doc["name"].GetString()) : "";
    if (name.size() > 64)
        name = name.substr(0, 64);

    std::string url = (doc.HasMember("url") && doc["url"].IsString()) ? trim(doc["url"].GetString()) : "";
    if (!url.empty())
    {
        std::string query = extractQueryString(url);
        string_multimap parsed;
        parseQueryIntoMap(query, parsed);
        if (query.empty() || getUrlArg(parsed, "target").empty() || getUrlArg(parsed, "url").empty())
        {
            response.status_code = 400;
            return jsonError("Slot url must be a valid /sub URL containing target and url parameters");
        }
    }

    SlotEntry saved;
    {
        std::lock_guard<std::mutex> lock(g_slots_mutex);
        loadSlotsLocked();
        auto it = std::find_if(g_slots.begin(), g_slots.end(), [&id](const SlotEntry &e) {
            return e.id == id;
        });
        long long now = static_cast<long long>(std::time(nullptr));
        if (it != g_slots.end())
        {
            if (doc.HasMember("name") && doc["name"].IsString())
                it->name = name;
            if (doc.HasMember("url") && doc["url"].IsString())
                it->url = url;
            it->updated_at = now;
            saved = *it;
        }
        else
        {
            SlotEntry entry;
            entry.id = id;
            entry.name = name.empty() ? ("槽位 " + id) : name;
            entry.url = url;
            entry.updated_at = now;
            g_slots.push_back(entry);
            saved = entry;
        }
        if (!saveSlotsLocked())
        {
            response.status_code = 500;
            return jsonError("Failed to save slots");
        }
    }

    rapidjson::StringBuffer sb;
    rapidjson::Writer<rapidjson::StringBuffer> writer(sb);
    writer.StartObject();
    writer.Key("slot");
    writeSlotJson(writer, saved);
    writer.EndObject();
    return sb.GetString();
}

std::string deleteSlot(RESPONSE_CALLBACK_ARGS)
{
    response.content_type = "application/json;charset=utf-8";
    if (!isSlotsAuthorized(request))
    {
        response.status_code = 403;
        return jsonError("Forbidden");
    }

    std::string id = trim(getUrlArg(request.argument, "id"));
    if (!isValidSlotId(id))
    {
        response.status_code = 400;
        return jsonError("Invalid or missing slot id");
    }

    {
        std::lock_guard<std::mutex> lock(g_slots_mutex);
        loadSlotsLocked();
        auto it = std::find_if(g_slots.begin(), g_slots.end(), [&id](const SlotEntry &e) {
            return e.id == id;
        });
        if (it == g_slots.end())
        {
            response.status_code = 404;
            return jsonError("Slot not found");
        }
        g_slots.erase(it);
        if (!saveSlotsLocked())
        {
            response.status_code = 500;
            return jsonError("Failed to save slots");
        }
    }

    rapidjson::StringBuffer sb;
    rapidjson::Writer<rapidjson::StringBuffer> writer(sb);
    writer.StartObject();
    writer.Key("ok");
    writer.Bool(true);
    writer.Key("id");
    writer.String(id.c_str(), static_cast<rapidjson::SizeType>(id.size()));
    writer.EndObject();
    return sb.GetString();
}
