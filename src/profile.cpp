// Parameter table and profiles (JSON: flat object {"key": number, ...}).
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include "../include/mousepath.h"
#include "params.h"

namespace mousepath {

const ParamDef kParams[ParamCount] = {
#define MP_DEF(name, key, group, label, def, lo, hi, help) {key, group, label, def, lo, hi, help},
    MP_PARAMS(MP_DEF)
#undef MP_DEF
};

} // namespace mousepath

using namespace mousepath;

namespace {

bool valid(int index) {
    return index >= 0 && index < ParamCount;
}

} // namespace

extern "C" {

int mp_param_count(void) {
    return ParamCount;
}
const char* mp_param_key(int i) {
    return valid(i) ? kParams[i].key : "";
}
const char* mp_param_group(int i) {
    return valid(i) ? kParams[i].group : "";
}
const char* mp_param_label(int i) {
    return valid(i) ? kParams[i].label : "";
}
const char* mp_param_help(int i) {
    return valid(i) ? kParams[i].help : "";
}
double mp_param_min(int i) {
    return valid(i) ? kParams[i].min : 0;
}
double mp_param_max(int i) {
    return valid(i) ? kParams[i].max : 0;
}
double mp_param_default(int i) {
    return valid(i) ? kParams[i].def : 0;
}

int mp_param_index(const char* key) {
    for (int i = 0; i < ParamCount; i++) {
        if (key && std::strcmp(kParams[i].key, key) == 0) {
            return i;
        }
    }
    return -1;
}

MpProfile* mp_profile_create(void) {
    auto* p = new MpProfile;
    mp_profile_reset(p);
    return p;
}

MpProfile* mp_profile_clone(const MpProfile* profile) {
    return profile ? new MpProfile(*profile) : mp_profile_create();
}

void mp_profile_destroy(MpProfile* profile) {
    delete profile;
}

void mp_profile_reset(MpProfile* profile) {
    for (int i = 0; i < ParamCount; i++) {
        profile->values[i] = kParams[i].def;
    }
}

double mp_profile_get(const MpProfile* profile, int index) {
    return valid(index) ? profile->values[index] : 0;
}

void mp_profile_set(MpProfile* profile, int index, double value) {
    if (valid(index)) {
        profile->values[index] = std::clamp(value, kParams[index].min, kParams[index].max);
    }
}

int mp_profile_load(MpProfile* profile, const char* path) {
    std::ifstream in(path);
    if (!in) {
        return 0;
    }
    std::stringstream buffer;
    buffer << in.rdbuf();
    const std::string text = buffer.str();
    // Minimal parser: look for "key" : number
    for (size_t pos = 0; (pos = text.find('"', pos)) != std::string::npos;) {
        const size_t end = text.find('"', pos + 1);
        if (end == std::string::npos) {
            break;
        }
        const std::string key = text.substr(pos + 1, end - pos - 1);
        size_t colon = text.find_first_not_of(" \t\r\n", end + 1);
        if (colon != std::string::npos && text[colon] == ':') {
            const char* start = text.c_str() + colon + 1;
            char* after = nullptr;
            const double value = std::strtod(start, &after);
            if (after != start) {
                mp_profile_set(profile, mp_param_index(key.c_str()), value);
            }
        }
        pos = end + 1;
    }
    return 1;
}

int mp_profile_save(const MpProfile* profile, const char* path) {
    std::ofstream out(path, std::ios::trunc);
    if (!out) {
        return 0;
    }
    out << "{\n";
    for (int i = 0; i < ParamCount; i++) {
        char line[160];
        std::snprintf(line, sizeof(line), "  \"%s\": %.6g%s\n", kParams[i].key, profile->values[i], i + 1 < ParamCount ? "," : "");
        out << line;
    }
    out << "}\n";
    return out.good() ? 1 : 0;
}

} // extern "C"
