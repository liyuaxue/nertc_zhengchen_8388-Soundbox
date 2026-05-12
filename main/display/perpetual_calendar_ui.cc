#include "perpetual_calendar_ui.h"

#include "application.h"
#include "board.h"
#include "display.h"
#include "display/lcd_display.h"
#include "display/lvgl_display/lvgl_ui_styles.h"

#include <cJSON.h>
#include <esp_log.h>
#include <font_awesome.h>
#include <lvgl.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>

LV_FONT_DECLARE(wnl_font);

extern "C" {
extern const lv_image_dsc_t Frame;
extern const lv_image_dsc_t aries;
extern const lv_image_dsc_t taurus;
extern const lv_image_dsc_t gemini;
extern const lv_image_dsc_t cancer;
extern const lv_image_dsc_t leo;
extern const lv_image_dsc_t virgo;
extern const lv_image_dsc_t libra;
extern const lv_image_dsc_t scorpio;
extern const lv_image_dsc_t sagittarius;
extern const lv_image_dsc_t capricornus;
extern const lv_image_dsc_t aquarius;
extern const lv_image_dsc_t pisces;
}

static const char* TAG = "PerpetualCal";

namespace {

constexpr const char* kHuangliUrl = "https://apix.iqfk.top/api/huangli";
static int FortuneScoreDigitCount(int v) {
    if (v < 0) {
        v = 0;
    }
    if (v >= 100) {
        return 3;
    }
    if (v >= 10) {
        return 2;
    }
    return 1;
}

static lv_coord_t FortuneScoreSlotWidthPx(int digits) {
    if (digits < 1) {
        digits = 1;
    }
    if (digits > 3) {
        digits = 3;
    }
    const lv_coord_t body_w = (lv_coord_t)((654 * digits + 15) / 16);
    return body_w + 10;
}

static void ApplyFortuneScoreSlotWidth(lv_obj_t* slot, int score) {
    if (slot == nullptr || !lv_obj_is_valid(slot)) {
        return;
    }
    lv_obj_set_width(slot, FortuneScoreSlotWidthPx(FortuneScoreDigitCount(score)));
}

static bool NetworkIconSuggestsConnected(const char* icon) {
    if (icon == nullptr || icon[0] == '\0') {
        return false;
    }
    return strcmp(icon, FONT_AWESOME_WIFI_SLASH) != 0 && strcmp(icon, FONT_AWESOME_SIGNAL_OFF) != 0;
}

static const char* JsonStringSafe(const cJSON* o) {
    if (o == nullptr || !cJSON_IsString(o) || o->valuestring == nullptr) {
        return "";
    }
    return o->valuestring;
}

static std::string JsonStringCopy(const cJSON* o) {
    const char* s = JsonStringSafe(o);
    return (s[0] != '\0') ? std::string(s) : std::string();
}

static std::string JsonLuckyNumCopy(const cJSON* o) {
    if (o == nullptr) {
        return {};
    }
    if (cJSON_IsNumber(o)) {
        char b[24];
        snprintf(b, sizeof(b), "%d", static_cast<int>(o->valuedouble));
        return std::string(b);
    }
    return JsonStringCopy(o);
}

/// 去掉 ASCII 空白与全角空格，便于解析。
static std::string StripUtf8Spaces(const std::string& raw) {
    std::string t;
    t.reserve(raw.size());
    for (size_t i = 0; i < raw.size();) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (std::isspace(c) != 0) {
            ++i;
            continue;
        }
        if (i + 2 < raw.size() && raw[i] == '\xe3' && raw[i + 1] == '\x80' && raw[i + 2] == '\x80') {
            i += 3;
            continue;
        }
        t.push_back(raw[i++]);
    }
    return t;
}

static size_t Utf8AppendNext(const std::string& t, size_t i, std::string* out) {
    if (i >= t.size()) {
        return i;
    }
    const unsigned char c = static_cast<unsigned char>(t[i]);
    size_t len = 1;
    if ((c & 0x80) == 0) {
        len = 1;
    } else if ((c & 0xE0) == 0xC0 && i + 1 < t.size()) {
        len = 2;
    } else if ((c & 0xF0) == 0xE0 && i + 2 < t.size()) {
        len = 3;
    } else if ((c & 0xF8) == 0xF0 && i + 3 < t.size()) {
        len = 4;
    }
    out->append(t, i, len);
    return i + len;
}

static bool EndsWithUtf8(const std::string& s, const char* u3) {
    return s.size() >= 3 && std::memcmp(s.data() + s.size() - 3, u3, 3) == 0;
}

/// 农历行：`农历` + 月日（去掉年份；句末「日」省略以便一行显示）；常见误写「甘六」→「廿六」。
static std::string FormatLunarLineForDisplay(const std::string& raw) {
    std::string t = StripUtf8Spaces(raw);
    static const char kNongli[] = "\xe5\x86\x9c\xe5\x8e\x86";
    static const char kNian[] = "\xe5\xb9\xb4";
    constexpr size_t kNongliB = sizeof(kNongli) - 1;
    constexpr size_t kNianB = sizeof(kNian) - 1;
    static const char kErLing[] = "\xe4\xba\x8c\xe9\x9b\xb6\xe4\xba\x8c\xe5\x85\xad\xe5\xb9\xb4";
    static const char kErLing2[] = "\xe4\xba\x8c\xe3\x80\x87\xe4\xba\x8c\xe5\x85\xad\xe5\xb9\xb4";
    static const char kRi[] = "\xe6\x97\xa5";
    static const char kGanLiu[] = "\xe7\x94\x98\xe5\x85\xad";
    static const char kNianLiu[] = "\xe5\xbb\xbf\xe5\x85\xad";

    std::string body;
    const size_t nl = t.find(kNongli);
    if (nl != std::string::npos) {
        body = t.substr(nl + kNongliB);
    } else {
        body = t;
    }
    while (body.size() >= sizeof(kErLing) - 1 && body.compare(0, sizeof(kErLing) - 1, kErLing) == 0) {
        body = body.substr(sizeof(kErLing) - 1);
    }
    while (body.size() >= sizeof(kErLing2) - 1 && body.compare(0, sizeof(kErLing2) - 1, kErLing2) == 0) {
        body = body.substr(sizeof(kErLing2) - 1);
    }
    static const char kErLiuNoNian[] = "\xe4\xba\x8c\xe9\x9b\xb6\xe4\xba\x8c\xe5\x85\xad";  // 二零二六（无「年」）
    while (body.size() >= sizeof(kErLiuNoNian) - 1 && body.compare(0, sizeof(kErLiuNoNian) - 1, kErLiuNoNian) == 0) {
        body = body.substr(sizeof(kErLiuNoNian) - 1);
    }
    while (body.size() >= 4 + kNianB && std::isdigit(static_cast<unsigned char>(body[0])) &&
           std::isdigit(static_cast<unsigned char>(body[1])) && std::isdigit(static_cast<unsigned char>(body[2])) &&
           std::isdigit(static_cast<unsigned char>(body[3])) && std::memcmp(&body[4], kNian, kNianB) == 0) {
        body = body.substr(4 + kNianB);
    }
    for (int k = 0; k < 2 && body.size() >= 6 + kNianB; ++k) {
        if (std::memcmp(&body[6], kNian, kNianB) != 0) {
            break;
        }
        body = body.substr(6 + kNianB);
    }
    if (body.size() >= 3 && std::memcmp(body.data() + body.size() - 3, kRi, 3) == 0) {
        body = body.substr(0, body.size() - 3);
    }
    for (;;) {
        const size_t p = body.find(kGanLiu);
        if (p == std::string::npos) {
            break;
        }
        body.replace(p, sizeof(kGanLiu) - 1, kNianLiu, sizeof(kNianLiu) - 1);
    }
    if (body.empty()) {
        return std::string("--");
    }
    return std::string(kNongli) + body;
}

/// 天干地支：在「年」「月」后补空格，与 `丙午年 癸巳月 丙戌日` 一致；原文已有空格则不再重复插入。
static std::string FormatGanzhiSpaced(const std::string& raw) {
    const std::string t = StripUtf8Spaces(raw);
    static const char kNian[] = "\xe5\xb9\xb4";
    static const char kYue[] = "\xe6\x9c\x88";
    std::string out;
    out.reserve(t.size() + 8);
    size_t i = 0;
    while (i < t.size()) {
        i = Utf8AppendNext(t, i, &out);
        if (i >= t.size()) {
            break;
        }
        if (EndsWithUtf8(out, kNian)) {
            if (t[i] != ' ' && !(i + 2 < t.size() && t[i] == '\xe3' && t[i + 1] == '\x80' && t[i + 2] == '\x80')) {
                out.push_back(' ');
            }
        } else if (EndsWithUtf8(out, kYue)) {
            if (t[i] != ' ' && !(i + 2 < t.size() && t[i] == '\xe3' && t[i + 1] == '\x80' && t[i + 2] == '\x80')) {
                out.push_back(' ');
            }
        }
    }
    return out.empty() ? std::string("--") : out;
}

static void ParseOverallFortune(const cJSON* xz, int* out_stars, int* out_score) {
    *out_stars = 0;
    *out_score = 0;
    if (xz == nullptr || !cJSON_IsObject(xz)) {
        return;
    }
    const cJSON* oz = cJSON_GetObjectItemCaseSensitive(xz, "综合运势");
    int raw = 0;
    if (oz != nullptr) {
        if (cJSON_IsNumber(oz)) {
            raw = static_cast<int>(oz->valuedouble);
        } else if (cJSON_IsString(oz) && oz->valuestring != nullptr) {
            raw = static_cast<int>(strtol(oz->valuestring, nullptr, 10));
        }
    }
    if (raw >= 0 && raw <= 5) {
        *out_stars = raw;
        *out_score = (raw <= 0) ? 0 : std::min(100, raw * 20);
    } else if (raw > 5) {
        int sc = raw > 100 ? 100 : raw;
        *out_score = sc;
        *out_stars = std::min(5, (sc + 19) / 20);
    }
}

static bool StrEqAsciiCi(const char* s, const char* lit) {
    if (s == nullptr || lit == nullptr) {
        return false;
    }
    for (; *lit != '\0'; ++s, ++lit) {
        if (tolower(static_cast<unsigned char>(*s)) != tolower(static_cast<unsigned char>(*lit))) {
            return false;
        }
    }
    return *s == '\0';
}

/// 黄历接口 `code` 可能是字符串 "ok" / "success" 或数字 0 / 200。
static bool HuangliCodeIndicatesSuccess(const cJSON* root) {
    const cJSON* code = cJSON_GetObjectItemCaseSensitive(root, "code");
    if (code == nullptr) {
        return true;
    }
    if (cJSON_IsBool(code)) {
        return cJSON_IsTrue(code);
    }
    if (cJSON_IsNumber(code)) {
        const double v = code->valuedouble;
        return v == 0.0 || v == 200.0;
    }
    if (cJSON_IsString(code) && code->valuestring != nullptr) {
        const char* s = code->valuestring;
        if (StrEqAsciiCi(s, "ok") || StrEqAsciiCi(s, "success")) {
            return true;
        }
        return strcmp(s, "0") == 0;
    }
    return false;
}

/// 正文可能在 `data` 对象内，或与 `code` 同级平铺在根上。
static const cJSON* HuangliResolvePayloadObject(cJSON* root) {
    const cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
    if (cJSON_IsObject(data)) {
        return data;
    }
    if (cJSON_GetObjectItemCaseSensitive(root, "时间") != nullptr || cJSON_GetObjectItemCaseSensitive(root, "农历") != nullptr) {
        return root;
    }
    return nullptr;
}

/// 上游 PHP 可能在 JSON 前输出告警 HTML；从首个 `{` 起解析有效对象。
static const char* HuangliJsonPayloadStart(const char* body) {
    if (body == nullptr) {
        return nullptr;
    }
    for (const char* p = body; *p != '\0'; ++p) {
        if (*p == '{') {
            return p;
        }
    }
    return nullptr;
}

static bool ParseHuangliBody(const char* body, PerpetualCalendarUI::HuangLiPayload* out) {
    if (body == nullptr || out == nullptr) {
        return false;
    }
    const unsigned char* bom = reinterpret_cast<const unsigned char*>(body);
    if (bom[0] == 0xEF && bom[1] == 0xBB && bom[2] == 0xBF) {
        body += 3;
    }
    const char* json = HuangliJsonPayloadStart(body);
    if (json == nullptr) {
        return false;
    }
    cJSON* root = cJSON_Parse(json);
    if (root == nullptr) {
        return false;
    }
    const cJSON* payload = HuangliResolvePayloadObject(root);
    if (payload == nullptr) {
        cJSON_Delete(root);
        return false;
    }
    if (!HuangliCodeIndicatesSuccess(root)) {
        cJSON_Delete(root);
        return false;
    }
    const cJSON* xz = cJSON_GetObjectItemCaseSensitive(payload, "星座运势");

    out->solar = JsonStringCopy(cJSON_GetObjectItemCaseSensitive(payload, "时间"));
    out->lunar = JsonStringCopy(cJSON_GetObjectItemCaseSensitive(payload, "农历"));
    out->ganzhi = JsonStringCopy(cJSON_GetObjectItemCaseSensitive(payload, "天干地支"));
    out->jieqi = JsonStringCopy(cJSON_GetObjectItemCaseSensitive(payload, "节气"));
    out->shichen = JsonStringCopy(cJSON_GetObjectItemCaseSensitive(payload, "时辰"));
    if (cJSON_IsObject(xz)) {
        out->quote = JsonStringCopy(cJSON_GetObjectItemCaseSensitive(xz, "今日一言"));
        ParseOverallFortune(xz, &out->overall, &out->fortune_score);
        out->lucky_color = JsonStringCopy(cJSON_GetObjectItemCaseSensitive(xz, "幸运颜色"));
        out->lucky_num = JsonLuckyNumCopy(cJSON_GetObjectItemCaseSensitive(xz, "幸运数字"));
        out->match_sign = JsonStringCopy(cJSON_GetObjectItemCaseSensitive(xz, "速配星座"));
    }
    cJSON_Delete(root);
    return !out->solar.empty();
}

static void StyleFortuneCard(lv_obj_t* card) {
    lv_obj_set_style_bg_color(card, lv_color_hex(0x1A1A1A), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 12, 0);
    lv_obj_set_style_border_width(card, 0, 0);
    lv_obj_set_style_shadow_width(card, 0, 0);
    lv_obj_set_style_pad_all(card, 12, 0);
    lv_obj_set_style_pad_row(card, 10, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
}

/// 三格内子卡片：浅灰底 + 圆角（与参考图一致）
static constexpr int32_t kFortuneLuckyIconSlotPx = 40;

static void StyleFortuneLuckyInnerBox(lv_obj_t* box) {
    lv_obj_set_height(box, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(box, lv_color_hex(0x2C2C2E), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(box, 10, 0);
    lv_obj_set_style_border_width(box, 0, 0);
    lv_obj_set_style_pad_hor(box, 8, 0);
    lv_obj_set_style_pad_ver(box, 8, 0);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(box, 10, 0);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
}

/// 左侧图标占位区：幸运色色点、幸运数 `Frame` 位图、速配星座 `constellation/*.c` 位图等。
static lv_obj_t* FortuneCreateImageSlotPlain(lv_obj_t* parent) {
    lv_obj_t* slot = lv_obj_create(parent);
    lv_obj_set_size(slot, kFortuneLuckyIconSlotPx, kFortuneLuckyIconSlotPx);
    lv_obj_set_style_bg_opa(slot, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(slot, 0, 0);
    lv_obj_set_style_pad_all(slot, 0, 0);
    lv_obj_set_flex_flow(slot, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(slot, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(slot, LV_OBJ_FLAG_SCROLLABLE);
    return slot;
}

static lv_obj_t* FortuneCreateZodiacIconSlot(lv_obj_t* parent) {
    lv_obj_t* slot = lv_obj_create(parent);
    lv_obj_set_size(slot, kFortuneLuckyIconSlotPx, kFortuneLuckyIconSlotPx);
    lv_obj_set_style_radius(slot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_grad_dir(slot, LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_bg_color(slot, lv_color_hex(0xE8F4FC), 0);
    lv_obj_set_style_bg_opa(slot, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(slot, 0, 0);
    lv_obj_set_flex_flow(slot, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(slot, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(slot, LV_OBJ_FLAG_SCROLLABLE);
    return slot;
}

static lv_obj_t* MakePurpleJieqiChip(lv_obj_t* parent, const lv_font_t* font) {
    lv_obj_t* chip = lv_obj_create(parent);
    lv_obj_set_style_bg_color(chip, lv_color_hex(0x6B4FA3), 0);
    lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(chip, 12, 0);
    lv_obj_set_style_border_width(chip, 0, 0);
    lv_obj_set_style_pad_hor(chip, 8, 0);
    lv_obj_set_style_pad_ver(chip, 4, 0);
    lv_obj_set_height(chip, LV_SIZE_CONTENT);
    lv_obj_set_width(chip, LV_SIZE_CONTENT);
    lv_obj_clear_flag(chip, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t* lb = lv_label_create(chip);
    lv_obj_set_style_text_font(lb, font, 0);
    lv_obj_set_style_text_color(lb, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_long_mode(lb, LV_LABEL_LONG_CLIP);
    lv_label_set_text(lb, "");
    lv_obj_center(lb);
    return chip;
}

static lv_obj_t* ChipLabel(lv_obj_t* chip) {
    if (chip == nullptr || !lv_obj_is_valid(chip)) {
        return nullptr;
    }
    const uint32_t n = lv_obj_get_child_cnt(chip);
    if (n == 0) {
        return nullptr;
    }
    lv_obj_t* c = lv_obj_get_child(chip, 0);
    return lv_obj_check_type(c, &lv_label_class) ? c : nullptr;
}

static const char kStarUtf8[] = "\xE2\x98\x85";  // ★

static void SetStarRow(lv_obj_t* const labels[5], int filled, const lv_font_t* font) {
    if (filled < 0) {
        filled = 0;
    }
    if (filled > 5) {
        filled = 5;
    }
    for (int i = 0; i < 5; ++i) {
        lv_obj_t* lb = labels[i];
        if (lb == nullptr || !lv_obj_is_valid(lb)) {
            continue;
        }
        lv_label_set_text(lb, kStarUtf8);
        lv_obj_set_style_text_font(lb, font, 0);
        lv_obj_set_style_transform_scale_x(lb, 256, 0);
        lv_obj_set_style_transform_scale_y(lb, 256, 0);
        lv_obj_set_style_text_color(lb, (i < filled) ? lv_color_hex(0xFFD60A) : lv_color_hex(0x636366), 0);
        lv_obj_set_style_text_letter_space(lb, 2, 0);
    }
}

static void LuckyColorGradient(const std::string& color_name, lv_color_t* out_a, lv_color_t* out_b) {
    lv_color_t a = lv_color_hex(0x00A676);
    lv_color_t b = lv_color_hex(0x2962FF);
    if (color_name.find("\xe7\xba\xa2") != std::string::npos) {  // 红
        a = lv_color_hex(0xFF3B30);
        b = lv_color_hex(0xFF9500);
    } else if (color_name.find("\xe9\xbb\x84") != std::string::npos) {  // 黄
        a = lv_color_hex(0xFFD60A);
        b = lv_color_hex(0xFF9F0A);
    } else if (color_name.find("\xe6\xb7\xb1\xe7\xbb\xbf") != std::string::npos) {  // 深绿
        a = lv_color_hex(0x0A3D2E);
        b = lv_color_hex(0x1B5E3A);
    } else if (color_name.find("\xe7\xbb\xbf") != std::string::npos) {  // 绿
        a = lv_color_hex(0x0D7D4D);
        b = lv_color_hex(0x34C759);
    } else if (color_name.find("\xe8\x93\x9d") != std::string::npos) {  // 蓝
        a = lv_color_hex(0x0A84FF);
        b = lv_color_hex(0x5E5CE6);
    } else if (color_name.find("\xe7\xb4\xab") != std::string::npos) {  // 紫
        a = lv_color_hex(0xAF52DE);
        b = lv_color_hex(0x5E5CE6);
    } else if (color_name.find("\xe9\xbb\x91") != std::string::npos) {  // 黑
        a = lv_color_hex(0x3A3A3C);
        b = lv_color_hex(0x1C1C1E);
    } else if (color_name.find("\xe7\x99\xbd") != std::string::npos || color_name.find("\xe9\x93\xb6") != std::string::npos) {  // 白 银
        a = lv_color_hex(0xE5E5EA);
        b = lv_color_hex(0xAEAEB2);
    } else if (color_name.find("\xe7\xb2\x89") != std::string::npos) {  // 粉
        a = lv_color_hex(0xFF2D55);
        b = lv_color_hex(0xFF6482);
    }
    *out_a = a;
    *out_b = b;
}

static void ApplyLuckyColorDotStyle(lv_obj_t* dot, const std::string& color_name) {
    if (dot == nullptr || !lv_obj_is_valid(dot)) {
        return;
    }
    lv_color_t a;
    lv_color_t b;
    LuckyColorGradient(color_name, &a, &b);
    lv_obj_set_style_bg_grad_dir(dot, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_color(dot, a, 0);
    lv_obj_set_style_bg_grad_color(dot, b, 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
}

/// 速配星座圆槽：浅底；图标 `image_recolor` 为深色。有幸运色文案时与幸运色同系（浅底 + 深色 tint）。
static void ApplyMatchZodiacSlotAndIconStyle(lv_obj_t* slot, lv_obj_t* img, const std::string& lucky_color) {
    if (slot == nullptr || !lv_obj_is_valid(slot)) {
        return;
    }
    lv_obj_set_style_bg_grad_dir(slot, LV_GRAD_DIR_NONE, 0);
    lv_color_t slot_bg = lv_color_hex(0xE8F4FC);
    lv_color_t icon_deep = lv_color_hex(0x0D47A1);
    if (!lucky_color.empty()) {
        lv_color_t a;
        lv_color_t b;
        LuckyColorGradient(lucky_color, &a, &b);
        slot_bg = lv_color_mix(a, lv_color_hex(0xFFFFFF), 235);
        icon_deep = lv_color_mix(b, lv_color_hex(0x000000), 72);
    }
    lv_obj_set_style_bg_color(slot, slot_bg, 0);
    lv_obj_set_style_bg_opa(slot, LV_OPA_COVER, 0);
    if (img != nullptr && lv_obj_is_valid(img)) {
        lv_obj_set_style_image_recolor(img, icon_deep, 0);
        lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, 0);
    }
}

/// 速配文案中的中文星座名 → `emo_gif/constellation/*.c` 位图（40×40）
static const lv_image_dsc_t* MatchSignZodiacImage(const std::string& s) {
    if (s.empty()) {
        return nullptr;
    }
    if (s.find("\xe7\x99\xbd\xe7\xbe\x8a") != std::string::npos) {
        return &aries;
    }
    if (s.find("\xe9\x87\x91\xe7\x89\x9b") != std::string::npos) {
        return &taurus;
    }
    if (s.find("\xe5\x8f\x8c\xe5\xad\x90") != std::string::npos) {
        return &gemini;
    }
    if (s.find("\xe5\xb7\xa8\xe8\x9f\xb9") != std::string::npos) {
        return &cancer;
    }
    if (s.find("\xe7\x8b\xae\xe5\xad\x90") != std::string::npos) {
        return &leo;
    }
    if (s.find("\xe5\xa4\x84\xe5\xa5\xb3") != std::string::npos) {
        return &virgo;
    }
    if (s.find("\xe5\xa4\xa9\xe7\xa7\xa4") != std::string::npos) {
        return &libra;
    }
    if (s.find("\xe5\xa4\xa9\xe8\x9d\x8e") != std::string::npos) {
        return &scorpio;
    }
    if (s.find("\xe5\xb0\x84\xe6\x89\x8b") != std::string::npos) {
        return &sagittarius;
    }
    if (s.find("\xe6\x91\xa9\xe7\xbe\xaf") != std::string::npos) {
        return &capricornus;
    }
    if (s.find("\xe6\xb0\xb4\xe7\x93\xb6") != std::string::npos) {
        return &aquarius;
    }
    if (s.find("\xe5\x8f\x8c\xe9\xb1\xbc") != std::string::npos) {
        return &pisces;
    }
    return nullptr;
}

/// 万年历正文：优先 small_text_font（14_1），否则退回主题 text_font
static const lv_font_t* CalendarBodyFont(LvglTheme* theme) {
    if (theme == nullptr) {
        return LV_FONT_DEFAULT;
    }
    if (theme->small_text_font() != nullptr && theme->small_text_font()->font() != nullptr) {
        return theme->small_text_font()->font();
    }
    if (theme->text_font() != nullptr && theme->text_font()->font() != nullptr) {
        return theme->text_font()->font();
    }
    return LV_FONT_DEFAULT;
}

}  // namespace

PerpetualCalendarUI::PerpetualCalendarUI(LvglDisplay* display) : display_(display) {}

PerpetualCalendarUI::~PerpetualCalendarUI() {
    Hide();
}

void PerpetualCalendarUI::BackButtonCallback(lv_event_t* e) {
    auto* ui = static_cast<PerpetualCalendarUI*>(lv_event_get_user_data(e));
    if (ui != nullptr) {
        ui->RequestNavigateBack();
    }
}

void PerpetualCalendarUI::RequestNavigateBack() {
    if (!is_visible_) {
        return;
    }
    Hide();
}

void PerpetualCalendarUI::UpdateTitleTime() {
    if (title_time_label_ == nullptr || !lv_obj_is_valid(title_time_label_)) {
        return;
    }
    const time_t now = time(nullptr);
    struct tm tmlocal {};
    localtime_r(&now, &tmlocal);
    char buf[8];
    strftime(buf, sizeof(buf), "%H:%M", &tmlocal);
    lv_label_set_text(title_time_label_, buf);
}

void PerpetualCalendarUI::UpdateStatusBarTick() {
    if (!is_visible_) {
        return;
    }
    if (title_time_label_ == nullptr || !lv_obj_is_valid(title_time_label_) ||
        network_label_ == nullptr || !lv_obj_is_valid(network_label_) ||
        battery_label_ == nullptr || !lv_obj_is_valid(battery_label_)) {
        return;
    }
    UpdateTitleTime();
    auto& board = Board::GetInstance();
    const char* network_icon = board.GetNetworkStateIcon();
    if (network_icon != nullptr) {
        lv_label_set_text(network_label_, network_icon);
    }
    int battery_level = 0;
    bool charging = false;
    bool discharging = false;
    if (board.GetBatteryLevel(battery_level, charging, discharging)) {
        const char* battery_icon = nullptr;
        if (charging) {
            battery_icon = FONT_AWESOME_BATTERY_BOLT;
        } else {
            const char* levels[] = {
                FONT_AWESOME_BATTERY_EMPTY,
                FONT_AWESOME_BATTERY_QUARTER,
                FONT_AWESOME_BATTERY_HALF,
                FONT_AWESOME_BATTERY_THREE_QUARTERS,
                FONT_AWESOME_BATTERY_FULL,
                FONT_AWESOME_BATTERY_FULL,
            };
            battery_icon = levels[battery_level / 20];
        }
        lv_label_set_text(battery_label_, battery_icon);
    }
}

void PerpetualCalendarUI::TimeTickCallback(lv_timer_t* t) {
    auto* ui = static_cast<PerpetualCalendarUI*>(lv_timer_get_user_data(t));
    if (ui == nullptr || ui->display_ == nullptr) {
        return;
    }
    ui->UpdateStatusBarTick();
}

void PerpetualCalendarUI::DestroyUI() {
    back_btn_ = nullptr;
    back_label_ = nullptr;
    title_time_label_ = nullptr;
    network_label_ = nullptr;
    battery_label_ = nullptr;
    status_bar_ = nullptr;
    scroll_ = nullptr;
    loading_label_ = nullptr;
    fortune_card_ = nullptr;
    fortune_card_meta_right_ = nullptr;
    lbl_fortune_dup_lunar_ = nullptr;
    lbl_fortune_dup_ganzhi_ = nullptr;
    lbl_fortune_dup_jieqi_ = nullptr;
    fortune_score_slot_ = nullptr;
    lbl_fortune_score_ = nullptr;
    score_stars_right_ = nullptr;
    lbl_overall_ = nullptr;
    stars_row_ = nullptr;
    for (int i = 0; i < 5; ++i) {
        star_lbl_[i] = nullptr;
    }
    lucky_row_ = nullptr;
    lucky_color_dot_ = nullptr;
    lbl_lucky_color_val_ = nullptr;
    lbl_lucky_color_cap_ = nullptr;
    img_lucky_num_frame_ = nullptr;
    lbl_lucky_num_val_ = nullptr;
    lbl_lucky_num_cap_ = nullptr;
    img_match_zodiac_ = nullptr;
    lbl_match_sign_val_ = nullptr;
    lbl_match_cap_ = nullptr;
    fortune_img_slot_color_ = nullptr;
    fortune_img_slot_num_ = nullptr;
    fortune_img_slot_match_ = nullptr;
    quote_row_ = nullptr;
    lbl_quote_mark_l_ = nullptr;
    lbl_quote_title_ = nullptr;
    lbl_quote_ = nullptr;
    lbl_quote_mark_r_ = nullptr;
    fortune_overall_stars_ = 0;
    fortune_last_score_ = 0;
    if (container_ != nullptr && lv_obj_is_valid(container_)) {
        lv_obj_del(container_);
    }
    container_ = nullptr;
    screen_ = nullptr;
}

void PerpetualCalendarUI::Hide() {
    if (!is_visible_) {
        return;
    }
    ++ui_epoch_;
    http_in_progress_.store(false);
    DisplayLockGuard lock(display_);
    LvglUiDeleteTimerSafe(clock_timer_);
    DestroyUI();
    is_visible_ = false;
}

void PerpetualCalendarUI::ApplyHuangliToUiLocked(uint32_t epoch, bool success, const char* err_msg,
                                                 const HuangLiPayload& d) {
    if (epoch != ui_epoch_ || !is_visible_) {
        return;
    }
    if (loading_label_ != nullptr && lv_obj_is_valid(loading_label_)) {
        if (!success && err_msg != nullptr) {
            lv_obj_remove_flag(loading_label_, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(loading_label_, err_msg);
        } else {
            lv_obj_add_flag(loading_label_, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (!success) {
        fortune_overall_stars_ = 0;
        SyncFortuneScrollLocked();
        if (auto* lcd = dynamic_cast<LcdDisplay*>(display_)) {
            lcd->RefreshScreenAssumeLvglLocked();
        }
        return;
    }
    const std::string lunar_shown = FormatLunarLineForDisplay(d.lunar);
    const std::string lunar_txt = lunar_shown.empty() ? std::string("--") : lunar_shown;
    const std::string gz_shown = FormatGanzhiSpaced(d.ganzhi);
    const std::string gz_txt = gz_shown.empty() ? std::string("--") : gz_shown;
    const char* jieqi_txt = d.jieqi.empty() ? "--" : d.jieqi.c_str();
    if (lbl_fortune_dup_lunar_ != nullptr && lv_obj_is_valid(lbl_fortune_dup_lunar_)) {
        lv_label_set_text(lbl_fortune_dup_lunar_, lunar_txt.c_str());
    }
    if (lbl_fortune_dup_ganzhi_ != nullptr && lv_obj_is_valid(lbl_fortune_dup_ganzhi_)) {
        lv_label_set_text(lbl_fortune_dup_ganzhi_, gz_txt.c_str());
    }
    if (lv_obj_t* jqd = ChipLabel(lbl_fortune_dup_jieqi_)) {
        lv_label_set_text(jqd, jieqi_txt);
    }
    if (lbl_fortune_score_ != nullptr && lv_obj_is_valid(lbl_fortune_score_)) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%d", d.fortune_score);
        lv_label_set_text(lbl_fortune_score_, buf);
        fortune_last_score_ = d.fortune_score;
        ApplyFortuneScoreSlotWidth(fortune_score_slot_, fortune_last_score_);
    }
    if (lbl_overall_ != nullptr && lv_obj_is_valid(lbl_overall_)) {
        lv_label_set_text(lbl_overall_, "综合运势");
    }
    const lv_font_t* tf = CalendarBodyFont(theme_);
    fortune_overall_stars_ = d.overall;
    SetStarRow(star_lbl_, d.overall, tf);

    if (lbl_lucky_color_val_ != nullptr && lv_obj_is_valid(lbl_lucky_color_val_)) {
        lv_label_set_text(lbl_lucky_color_val_, d.lucky_color.empty() ? "\xe2\x80\x94" : d.lucky_color.c_str());
    }
    ApplyLuckyColorDotStyle(lucky_color_dot_, d.lucky_color);
    if (lbl_lucky_num_val_ != nullptr && lv_obj_is_valid(lbl_lucky_num_val_)) {
        lv_label_set_text(lbl_lucky_num_val_, d.lucky_num.empty() ? "\xe2\x80\x94" : d.lucky_num.c_str());
    }
    if (lbl_match_sign_val_ != nullptr && lv_obj_is_valid(lbl_match_sign_val_)) {
        lv_label_set_text(lbl_match_sign_val_, d.match_sign.empty() ? "\xe2\x80\x94" : d.match_sign.c_str());
    }
    if (img_match_zodiac_ != nullptr && lv_obj_is_valid(img_match_zodiac_)) {
        const lv_image_dsc_t* z = MatchSignZodiacImage(d.match_sign);
        if (z != nullptr) {
            lv_image_set_src(img_match_zodiac_, z);
            lv_obj_remove_flag(img_match_zodiac_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(img_match_zodiac_, LV_OBJ_FLAG_HIDDEN);
        }
    }
    ApplyMatchZodiacSlotAndIconStyle(fortune_img_slot_match_, img_match_zodiac_, d.lucky_color);
    if (lbl_quote_ != nullptr && lv_obj_is_valid(lbl_quote_)) {
        lv_label_set_text(lbl_quote_, d.quote.empty() ? "\xe2\x80\x94" : d.quote.c_str());
    }
    SyncFortuneScrollLocked();
    if (auto* lcd = dynamic_cast<LcdDisplay*>(display_)) {
        lcd->RefreshScreenAssumeLvglLocked();
    }
}

void PerpetualCalendarUI::SyncFortuneScrollLocked() {
    if (scroll_ == nullptr || !lv_obj_is_valid(scroll_) || fortune_card_ == nullptr || !lv_obj_is_valid(fortune_card_)) {
        return;
    }
    lv_obj_update_layout(scroll_);
    const lv_coord_t pad_t = lv_obj_get_style_pad_top(scroll_, LV_PART_MAIN);
    const lv_coord_t pad_b = lv_obj_get_style_pad_bottom(scroll_, LV_PART_MAIN);
    const lv_coord_t view_inner = lv_obj_get_height(scroll_) - pad_t - pad_b;
    const lv_coord_t cy = lv_obj_get_y(fortune_card_);
    const lv_coord_t ch = lv_obj_get_height(fortune_card_);
    const lv_coord_t total = cy + ch;
    constexpr lv_coord_t kTolPx = 2;
    if (total <= view_inner + kTolPx) {
        lv_obj_remove_flag(scroll_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_scroll_to_y(scroll_, 0, LV_ANIM_OFF);
    } else {
        lv_obj_add_flag(scroll_, LV_OBJ_FLAG_SCROLLABLE);
    }
}

bool PerpetualCalendarUI::ScheduleFetchHuangli(uint32_t epoch) {
    if (!is_visible_ || epoch != ui_epoch_) {
        return false;
    }
    bool expected = false;
    if (!http_in_progress_.compare_exchange_strong(expected, true)) {
        return false;
    }
    {
        DisplayLockGuard lock(display_);
        if (!is_visible_ || epoch != ui_epoch_) {
            http_in_progress_.store(false);
            return false;
        }
        if (loading_label_ != nullptr && lv_obj_is_valid(loading_label_)) {
            lv_obj_remove_flag(loading_label_, LV_OBJ_FLAG_HIDDEN);
            const lv_font_t* load_font =
                (theme_ != nullptr && theme_->text_font() != nullptr && theme_->text_font()->font() != nullptr)
                    ? theme_->text_font()->font()
                    : LV_FONT_DEFAULT;
            lv_obj_set_style_text_font(loading_label_, load_font, 0);
            lv_label_set_text(loading_label_, "加载中…");
        }
    }
    Application::GetInstance().Schedule([this, epoch]() { RunFetchHuangli(epoch); });
    return true;
}

void PerpetualCalendarUI::RunFetchHuangli(uint32_t epoch) {
    auto post_ui = [this, epoch](bool ok, const char* err, const HuangLiPayload& d) {
        Application::GetInstance().Schedule([this, epoch, ok, err = std::string(err ? err : ""), d]() {
            DisplayLockGuard lock(display_);
            if (epoch != ui_epoch_ || !is_visible_) {
                return;
            }
            http_in_progress_.store(false);
            ApplyHuangliToUiLocked(epoch, ok, ok ? nullptr : err.c_str(), d);
        });
    };

    if (epoch != ui_epoch_) {
        return;
    }
    const char* net_icon = Board::GetInstance().GetNetworkStateIcon();
    if (!NetworkIconSuggestsConnected(net_icon)) {
        HuangLiPayload empty;
        post_ui(false, "网络未连接", empty);
        return;
    }
    auto* network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        HuangLiPayload empty;
        post_ui(false, "网络未就绪", empty);
        return;
    }
    auto http = network->CreateHttp(0);
    if (http == nullptr || !http->Open("GET", kHuangliUrl)) {
        HuangLiPayload empty;
        post_ui(false, "无法连接服务", empty);
        ESP_LOGW(TAG, "huangli: HTTP open failed");
        return;
    }
    const int code = http->GetStatusCode();
    if (code != 200) {
        http->Close();
        HuangLiPayload empty;
        post_ui(false, "服务暂时不可用", empty);
        ESP_LOGW(TAG, "huangli: HTTP %d", code);
        return;
    }
    const std::string body = http->ReadAll();
    http->Close();

    HuangLiPayload d;
    if (!ParseHuangliBody(body.c_str(), &d)) {
        HuangLiPayload empty;
        post_ui(false, "数据解析失败", empty);
        ESP_LOGW(TAG, "huangli: parse failed len=%u", static_cast<unsigned>(body.size()));
        return;
    }
    ESP_LOGI(TAG, "huangli: ok");
    post_ui(true, nullptr, d);
}

void PerpetualCalendarUI::SetTheme(LvglTheme* theme) {
    theme_ = theme;
    if (!is_visible_ || theme_ == nullptr || container_ == nullptr || !lv_obj_is_valid(container_)) {
        return;
    }
    DisplayLockGuard lock(display_);
    lvgl_ui_styles_apply_theme(theme_);
    const lv_color_t tc = theme_->text_color();
    const lv_font_t* bar_font = theme_->text_font() != nullptr ? theme_->text_font()->font() : LV_FONT_DEFAULT;
    const lv_font_t* body_font = CalendarBodyFont(theme_);
    const lv_font_t* bf = theme_->large_icon_font() != nullptr && theme_->large_icon_font()->font() != nullptr
        ? theme_->large_icon_font()->font()
        : (theme_->icon_font() != nullptr ? theme_->icon_font()->font() : LV_FONT_DEFAULT);

    if (back_label_ != nullptr && lv_obj_is_valid(back_label_)) {
        lv_obj_set_style_text_font(back_label_, bf, 0);
        lv_obj_set_style_text_color(back_label_, tc, 0);
    }
    if (title_time_label_ != nullptr && lv_obj_is_valid(title_time_label_)) {
        lv_obj_set_style_text_font(title_time_label_, bar_font, 0);
        lv_obj_set_style_text_color(title_time_label_, tc, 0);
    }
    LvglUiApplyNetworkBatteryFonts(network_label_, battery_label_, theme_, tc);

    auto style_label = [&](lv_obj_t* o, lv_color_t col) {
        if (o != nullptr && lv_obj_is_valid(o)) {
            lv_obj_set_style_text_font(o, body_font, 0);
            lv_obj_set_style_text_color(o, col, 0);
        }
    };
    if (loading_label_ != nullptr && lv_obj_is_valid(loading_label_)) {
        lv_obj_set_style_text_font(loading_label_, bar_font, 0);
        lv_obj_set_style_text_color(loading_label_, lv_color_hex(0xAAAAAA), 0);
    }
    if (lbl_fortune_dup_lunar_ != nullptr && lv_obj_is_valid(lbl_fortune_dup_lunar_)) {
        lv_obj_set_style_text_font(lbl_fortune_dup_lunar_, bar_font, 0);
        lv_obj_set_style_text_color(lbl_fortune_dup_lunar_, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_text_align(lbl_fortune_dup_lunar_, LV_TEXT_ALIGN_LEFT, 0);
    }
    if (lbl_fortune_dup_ganzhi_ != nullptr && lv_obj_is_valid(lbl_fortune_dup_ganzhi_)) {
        lv_obj_set_style_text_font(lbl_fortune_dup_ganzhi_, body_font, 0);
        lv_obj_set_style_text_color(lbl_fortune_dup_ganzhi_, lv_color_hex(0x8E8E93), 0);
        lv_obj_set_style_text_align(lbl_fortune_dup_ganzhi_, LV_TEXT_ALIGN_LEFT, 0);
    }
    if (lbl_fortune_dup_jieqi_ != nullptr && lv_obj_is_valid(lbl_fortune_dup_jieqi_)) {
        if (lv_obj_t* lb = ChipLabel(lbl_fortune_dup_jieqi_)) {
            lv_obj_set_style_text_font(lb, body_font, 0);
            lv_obj_set_style_text_color(lb, lv_color_hex(0xFFFFFF), 0);
        }
    }

    if (lbl_fortune_score_ != nullptr && lv_obj_is_valid(lbl_fortune_score_)) {
        lv_obj_set_style_text_font(lbl_fortune_score_, &wnl_font, 0);
        lv_obj_set_style_text_color(lbl_fortune_score_, lv_color_hex(0xFFFFFF), 0);
        ApplyFortuneScoreSlotWidth(fortune_score_slot_, fortune_last_score_);
    }
    style_label(lbl_overall_, lv_color_hex(0x8E8E93));
    if (lbl_overall_ != nullptr && lv_obj_is_valid(lbl_overall_)) {
        lv_obj_set_style_text_align(lbl_overall_, LV_TEXT_ALIGN_LEFT, 0);
    }
    SetStarRow(star_lbl_, fortune_overall_stars_, body_font);
    style_label(lbl_lucky_color_val_, lv_color_hex(0xFFFFFF));
    style_label(lbl_lucky_color_cap_, lv_color_hex(0x8E8E93));
    style_label(lbl_lucky_num_val_, lv_color_hex(0xFFFFFF));
    style_label(lbl_lucky_num_cap_, lv_color_hex(0x8E8E93));
    style_label(lbl_match_sign_val_, lv_color_hex(0xFFFFFF));
    style_label(lbl_match_cap_, lv_color_hex(0x8E8E93));
    style_label(lbl_quote_title_, lv_color_hex(0x8E8E93));
    if (lbl_quote_ != nullptr && lv_obj_is_valid(lbl_quote_)) {
        lv_obj_set_style_text_font(lbl_quote_, bar_font, 0);
        lv_obj_set_style_text_color(lbl_quote_, lv_color_hex(0xFFFFFF), 0);
    }
    if (lbl_quote_mark_l_ != nullptr && lv_obj_is_valid(lbl_quote_mark_l_)) {
        lv_obj_set_style_text_font(lbl_quote_mark_l_, body_font, 0);
        lv_obj_set_style_text_color(lbl_quote_mark_l_, lv_color_hex(0x636366), 0);
        lv_obj_set_style_transform_scale_x(lbl_quote_mark_l_, 320, 0);
        lv_obj_set_style_transform_scale_y(lbl_quote_mark_l_, 320, 0);
    }
    if (lbl_quote_mark_r_ != nullptr && lv_obj_is_valid(lbl_quote_mark_r_)) {
        lv_obj_set_style_text_font(lbl_quote_mark_r_, body_font, 0);
        lv_obj_set_style_text_color(lbl_quote_mark_r_, lv_color_hex(0x636366), 0);
        lv_obj_set_style_transform_scale_x(lbl_quote_mark_r_, 320, 0);
        lv_obj_set_style_transform_scale_y(lbl_quote_mark_r_, 320, 0);
    }
    SyncFortuneScrollLocked();
}

void PerpetualCalendarUI::Show() {
    if (is_visible_) {
        return;
    }
    if (display_ == nullptr) {
        return;
    }

    if (auto* lcd = dynamic_cast<LcdDisplay*>(display_)) {
        lcd->DismissLauncherOverlayPagesExcept(LauncherOverlayKind::kPerpetualCalendar);
    }

    uint32_t epoch = 0;
    {
        DisplayLockGuard lock(display_);

        if (theme_ == nullptr) {
            theme_ = static_cast<LvglTheme*>(display_->GetTheme());
        }
        if (theme_ == nullptr) {
            ESP_LOGE(TAG, "Theme is null");
            return;
        }

        ++ui_epoch_;
        epoch = ui_epoch_;

        lvgl_ui_styles_apply_theme(theme_);
        const lv_font_t* bar_font =
            (theme_->text_font() != nullptr && theme_->text_font()->font() != nullptr) ? theme_->text_font()->font()
                                                                                        : LV_FONT_DEFAULT;
        const lv_font_t* body_font = CalendarBodyFont(theme_);
        const lv_font_t* icon_font =
            (theme_->icon_font() != nullptr && theme_->icon_font()->font() != nullptr) ? theme_->icon_font()->font()
                                                                                        : LV_FONT_DEFAULT;
        const lv_font_t* back_icon_font = theme_->large_icon_font() != nullptr && theme_->large_icon_font()->font() != nullptr
            ? theme_->large_icon_font()->font()
            : icon_font;
        const lv_color_t tc = theme_->text_color();

        screen_ = lv_screen_active();
        container_ = lv_obj_create(screen_);
        lv_obj_set_size(container_, LV_HOR_RES, LV_VER_RES);
        lv_obj_set_style_pad_all(container_, 0, 0);
        lv_obj_set_style_radius(container_, 0, 0);
        lv_obj_set_style_border_width(container_, 0, 0);
        lv_obj_set_style_bg_opa(container_, LV_OPA_COVER, 0);
        lv_obj_clear_flag(container_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(container_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(container_, LV_OBJ_FLAG_GESTURE_BUBBLE);
        lv_obj_set_style_bg_color(container_, lv_color_hex(0x000000), 0);
        lv_obj_move_foreground(container_);

        status_bar_ = lv_obj_create(container_);
        lv_obj_set_size(status_bar_, LV_HOR_RES, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(status_bar_, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(status_bar_, 0, 0);
        lv_obj_set_flex_flow(status_bar_, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_left(status_bar_, 6, 0);
        lv_obj_set_style_pad_right(status_bar_, 8, 0);
        lv_obj_set_style_pad_top(status_bar_, 6, 0);
        lv_obj_set_style_pad_bottom(status_bar_, 6, 0);
        lv_obj_set_flex_align(status_bar_, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_clear_flag(status_bar_, LV_OBJ_FLAG_SCROLLABLE);

        back_btn_ = lv_btn_create(status_bar_);
        lv_obj_set_size(back_btn_, 64, 48);
        lv_obj_set_style_bg_opa(back_btn_, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(back_btn_, 0, 0);
        lv_obj_set_style_shadow_width(back_btn_, 0, 0);
        lv_obj_set_style_pad_all(back_btn_, 0, 0);
        lv_obj_add_event_cb(back_btn_, BackButtonCallback, LV_EVENT_CLICKED, this);
        back_label_ = lv_label_create(back_btn_);
        lv_obj_set_style_text_font(back_label_, back_icon_font, 0);
        lv_label_set_text(back_label_, FONT_AWESOME_ANGLE_LEFT);
        lv_obj_set_style_text_color(back_label_, tc, 0);
        lv_obj_center(back_label_);

        title_time_label_ = lv_label_create(status_bar_);
        lv_obj_set_flex_grow(title_time_label_, 1);
        lv_obj_set_style_text_align(title_time_label_, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(title_time_label_, bar_font, 0);
        lv_obj_set_style_text_color(title_time_label_, tc, 0);

        network_label_ = lv_label_create(status_bar_);
        battery_label_ = lv_label_create(status_bar_);
        LvglUiApplyNetworkBatteryFonts(network_label_, battery_label_, theme_, tc);

        lv_obj_update_layout(status_bar_);
        const lv_coord_t sb_h = lv_obj_get_height(status_bar_);

        scroll_ = lv_obj_create(container_);
        lv_obj_set_size(scroll_, LV_HOR_RES, LV_VER_RES - sb_h);
        lv_obj_set_pos(scroll_, 0, sb_h);
        lv_obj_set_style_pad_left(scroll_, 16, 0);
        lv_obj_set_style_pad_right(scroll_, 16, 0);
        lv_obj_set_style_pad_top(scroll_, 6, 0);
        lv_obj_set_style_pad_bottom(scroll_, 10, 0);
        lv_obj_set_style_pad_row(scroll_, 8, 0);
        lv_obj_set_style_border_width(scroll_, 0, 0);
        lv_obj_set_style_bg_opa(scroll_, LV_OPA_TRANSP, 0);
        lv_obj_set_flex_flow(scroll_, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(scroll_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_add_flag(scroll_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scroll_dir(scroll_, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(scroll_, LV_SCROLLBAR_MODE_OFF);

        fortune_card_ = lv_obj_create(scroll_);
        lv_obj_set_width(fortune_card_, LV_PCT(100));
        lv_obj_set_height(fortune_card_, LV_SIZE_CONTENT);
        StyleFortuneCard(fortune_card_);

        loading_label_ = lv_label_create(fortune_card_);
        lv_obj_set_width(loading_label_, LV_PCT(100));
        lv_label_set_long_mode(loading_label_, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(loading_label_, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(loading_label_, bar_font, 0);
        lv_obj_set_style_text_color(loading_label_, lv_color_hex(0xAAAAAA), 0);
        lv_label_set_text(loading_label_, "");
        lv_obj_set_style_pad_bottom(loading_label_, 8, 0);
        lv_obj_add_flag(loading_label_, LV_OBJ_FLAG_HIDDEN);

        lv_obj_t* score_row = lv_obj_create(fortune_card_);
        lv_obj_set_width(score_row, LV_PCT(100));
        lv_obj_set_height(score_row, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(score_row, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(score_row, 0, 0);
        lv_obj_set_style_pad_all(score_row, 0, 0);
        lv_obj_set_flex_flow(score_row, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(score_row, 10, 0);
        lv_obj_set_flex_align(score_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
        lv_obj_clear_flag(score_row, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t* score_left_wrap = lv_obj_create(score_row);
        fortune_score_slot_ = score_left_wrap;
        lv_obj_set_flex_grow(score_left_wrap, 0);
        ApplyFortuneScoreSlotWidth(score_left_wrap, 0);
        lv_obj_set_height(score_left_wrap, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(score_left_wrap, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(score_left_wrap, 0, 0);
        lv_obj_set_style_pad_all(score_left_wrap, 0, 0);
        lv_obj_clear_flag(score_left_wrap, LV_OBJ_FLAG_SCROLLABLE);

        lbl_fortune_score_ = lv_label_create(score_left_wrap);
        lv_obj_set_width(lbl_fortune_score_, LV_PCT(100));
        lv_label_set_long_mode(lbl_fortune_score_, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_align(lbl_fortune_score_, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_style_text_font(lbl_fortune_score_, &wnl_font, 0);
        lv_obj_set_style_text_color(lbl_fortune_score_, lv_color_hex(0xFFFFFF), 0);
        lv_label_set_text(lbl_fortune_score_, "0");

        score_stars_right_ = lv_obj_create(score_row);
        lv_obj_set_flex_grow(score_stars_right_, 0);
        lv_obj_set_width(score_stars_right_, LV_SIZE_CONTENT);
        lv_obj_set_height(score_stars_right_, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(score_stars_right_, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(score_stars_right_, 0, 0);
        lv_obj_set_style_pad_all(score_stars_right_, 0, 0);
        lv_obj_set_flex_flow(score_stars_right_, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(score_stars_right_, 4, 0);
        lv_obj_set_flex_align(score_stars_right_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_clear_flag(score_stars_right_, LV_OBJ_FLAG_SCROLLABLE);

        lbl_overall_ = lv_label_create(score_stars_right_);
        lv_obj_set_style_text_align(lbl_overall_, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_style_text_font(lbl_overall_, body_font, 0);
        lv_obj_set_style_text_color(lbl_overall_, lv_color_hex(0x8E8E93), 0);
        lv_label_set_text(lbl_overall_, "综合运势");

        stars_row_ = lv_obj_create(score_stars_right_);
        lv_obj_set_width(stars_row_, LV_SIZE_CONTENT);
        lv_obj_set_height(stars_row_, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(stars_row_, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(stars_row_, 0, 0);
        lv_obj_set_style_pad_all(stars_row_, 0, 0);
        lv_obj_set_flex_flow(stars_row_, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(stars_row_, 4, 0);
        lv_obj_clear_flag(stars_row_, LV_OBJ_FLAG_SCROLLABLE);
        for (int i = 0; i < 5; ++i) {
            star_lbl_[i] = lv_label_create(stars_row_);
        }
        SetStarRow(star_lbl_, 0, body_font);

        lv_obj_t* score_meta_divider = lv_obj_create(score_row);
        lv_obj_set_size(score_meta_divider, 1, 52);
        lv_obj_set_style_bg_color(score_meta_divider, lv_color_hex(0x3A3A3C), 0);
        lv_obj_set_style_bg_opa(score_meta_divider, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(score_meta_divider, 0, 0);
        lv_obj_set_style_radius(score_meta_divider, 0, 0);
        lv_obj_set_flex_grow(score_meta_divider, 0);
        lv_obj_clear_flag(score_meta_divider, LV_OBJ_FLAG_SCROLLABLE);

        fortune_card_meta_right_ = lv_obj_create(score_row);
        lv_obj_set_flex_grow(fortune_card_meta_right_, 1);
        lv_obj_set_style_min_width(fortune_card_meta_right_, 0, 0);
        lv_obj_set_height(fortune_card_meta_right_, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(fortune_card_meta_right_, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(fortune_card_meta_right_, 0, 0);
        lv_obj_set_style_pad_all(fortune_card_meta_right_, 0, 0);
        lv_obj_set_flex_flow(fortune_card_meta_right_, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(fortune_card_meta_right_, 4, 0);
        lv_obj_set_flex_align(fortune_card_meta_right_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_clear_flag(fortune_card_meta_right_, LV_OBJ_FLAG_SCROLLABLE);

        // 与主日期区一致：农历 + 节气同一行；本列左对齐
        lv_obj_t* dup_lj_row = lv_obj_create(fortune_card_meta_right_);
        lv_obj_set_width(dup_lj_row, LV_PCT(100));
        lv_obj_set_height(dup_lj_row, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(dup_lj_row, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(dup_lj_row, 0, 0);
        lv_obj_set_style_pad_all(dup_lj_row, 0, 0);
        lv_obj_set_flex_flow(dup_lj_row, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(dup_lj_row, 6, 0);
        lv_obj_set_flex_align(dup_lj_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_clear_flag(dup_lj_row, LV_OBJ_FLAG_SCROLLABLE);

        lbl_fortune_dup_lunar_ = lv_label_create(dup_lj_row);
        lv_obj_set_width(lbl_fortune_dup_lunar_, LV_SIZE_CONTENT);
        lv_label_set_long_mode(lbl_fortune_dup_lunar_, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(lbl_fortune_dup_lunar_, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_style_text_font(lbl_fortune_dup_lunar_, bar_font, 0);
        lv_obj_set_style_text_color(lbl_fortune_dup_lunar_, lv_color_hex(0xFFFFFF), 0);
        lv_label_set_text(lbl_fortune_dup_lunar_, "--");

        lbl_fortune_dup_jieqi_ = MakePurpleJieqiChip(dup_lj_row, body_font);
        if (lv_obj_t* jqd = ChipLabel(lbl_fortune_dup_jieqi_)) {
            lv_label_set_text(jqd, "--");
        }

        lbl_fortune_dup_ganzhi_ = lv_label_create(fortune_card_meta_right_);
        lv_obj_set_width(lbl_fortune_dup_ganzhi_, LV_PCT(100));
        lv_label_set_long_mode(lbl_fortune_dup_ganzhi_, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(lbl_fortune_dup_ganzhi_, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_style_text_font(lbl_fortune_dup_ganzhi_, body_font, 0);
        lv_obj_set_style_text_color(lbl_fortune_dup_ganzhi_, lv_color_hex(0x8E8E93), 0);
        lv_label_set_text(lbl_fortune_dup_ganzhi_, "--");

        lucky_row_ = lv_obj_create(fortune_card_);
        lv_obj_set_width(lucky_row_, LV_PCT(100));
        lv_obj_set_height(lucky_row_, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(lucky_row_, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(lucky_row_, 0, 0);
        lv_obj_set_style_pad_all(lucky_row_, 0, 0);
        lv_obj_set_flex_flow(lucky_row_, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(lucky_row_, 6, 0);
        lv_obj_set_flex_align(lucky_row_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_clear_flag(lucky_row_, LV_OBJ_FLAG_SCROLLABLE);

        auto make_lucky_box_with_dot = [&](lv_obj_t** out_slot, lv_obj_t** out_dot, lv_obj_t** out_val, lv_obj_t** out_cap,
                                           const char* cap_utf8) {
            lv_obj_t* box = lv_obj_create(lucky_row_);
            lv_obj_set_flex_grow(box, 1);
            StyleFortuneLuckyInnerBox(box);
            *out_slot = FortuneCreateImageSlotPlain(box);
            *out_dot = lv_obj_create(*out_slot);
            lv_obj_set_size(*out_dot, 32, 32);
            lv_obj_set_style_radius(*out_dot, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_border_width(*out_dot, 0, 0);
            ApplyLuckyColorDotStyle(*out_dot, "");
            lv_obj_t* text_col = lv_obj_create(box);
            lv_obj_set_flex_grow(text_col, 1);
            lv_obj_set_height(text_col, LV_SIZE_CONTENT);
            lv_obj_set_style_bg_opa(text_col, LV_OPA_TRANSP, 0);
            lv_obj_set_style_border_width(text_col, 0, 0);
            lv_obj_set_style_pad_all(text_col, 0, 0);
            lv_obj_set_flex_flow(text_col, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_style_pad_row(text_col, 2, 0);
            lv_obj_set_flex_align(text_col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
            lv_obj_clear_flag(text_col, LV_OBJ_FLAG_SCROLLABLE);
            *out_val = lv_label_create(text_col);
            lv_obj_set_width(*out_val, LV_PCT(100));
            lv_label_set_long_mode(*out_val, LV_LABEL_LONG_WRAP);
            lv_obj_set_style_text_align(*out_val, LV_TEXT_ALIGN_LEFT, 0);
            lv_obj_set_style_text_font(*out_val, body_font, 0);
            lv_obj_set_style_text_color(*out_val, lv_color_hex(0xFFFFFF), 0);
            lv_label_set_text(*out_val, "\xe2\x80\x94");
            *out_cap = lv_label_create(text_col);
            lv_obj_set_width(*out_cap, LV_PCT(100));
            lv_obj_set_style_text_align(*out_cap, LV_TEXT_ALIGN_LEFT, 0);
            lv_obj_set_style_text_font(*out_cap, body_font, 0);
            lv_obj_set_style_text_color(*out_cap, lv_color_hex(0x8E8E93), 0);
            lv_label_set_text(*out_cap, cap_utf8);
        };

        make_lucky_box_with_dot(&fortune_img_slot_color_, &lucky_color_dot_, &lbl_lucky_color_val_, &lbl_lucky_color_cap_,
                                "\xe5\xb9\xb8\xe8\xbf\x90\xe8\x89\xb2");

        {
            lv_obj_t* box = lv_obj_create(lucky_row_);
            lv_obj_set_flex_grow(box, 1);
            StyleFortuneLuckyInnerBox(box);
            fortune_img_slot_num_ = FortuneCreateImageSlotPlain(box);
            img_lucky_num_frame_ = lv_image_create(fortune_img_slot_num_);
            lv_obj_set_size(img_lucky_num_frame_, kFortuneLuckyIconSlotPx, kFortuneLuckyIconSlotPx);
            lv_image_set_src(img_lucky_num_frame_, &Frame);
            lv_obj_center(img_lucky_num_frame_);
            lv_obj_clear_flag(img_lucky_num_frame_, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_t* text_col = lv_obj_create(box);
            lv_obj_set_flex_grow(text_col, 1);
            lv_obj_set_height(text_col, LV_SIZE_CONTENT);
            lv_obj_set_style_bg_opa(text_col, LV_OPA_TRANSP, 0);
            lv_obj_set_style_border_width(text_col, 0, 0);
            lv_obj_set_style_pad_all(text_col, 0, 0);
            lv_obj_set_flex_flow(text_col, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_style_pad_row(text_col, 2, 0);
            lv_obj_set_flex_align(text_col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
            lv_obj_clear_flag(text_col, LV_OBJ_FLAG_SCROLLABLE);
            lbl_lucky_num_val_ = lv_label_create(text_col);
            lv_obj_set_width(lbl_lucky_num_val_, LV_PCT(100));
            lv_label_set_long_mode(lbl_lucky_num_val_, LV_LABEL_LONG_WRAP);
            lv_obj_set_style_text_align(lbl_lucky_num_val_, LV_TEXT_ALIGN_LEFT, 0);
            lv_obj_set_style_text_font(lbl_lucky_num_val_, body_font, 0);
            lv_obj_set_style_text_color(lbl_lucky_num_val_, lv_color_hex(0xFFFFFF), 0);
            lv_label_set_text(lbl_lucky_num_val_, "\xe2\x80\x94");
            lbl_lucky_num_cap_ = lv_label_create(text_col);
            lv_obj_set_width(lbl_lucky_num_cap_, LV_PCT(100));
            lv_obj_set_style_text_align(lbl_lucky_num_cap_, LV_TEXT_ALIGN_LEFT, 0);
            lv_obj_set_style_text_font(lbl_lucky_num_cap_, body_font, 0);
            lv_obj_set_style_text_color(lbl_lucky_num_cap_, lv_color_hex(0x8E8E93), 0);
            lv_label_set_text(lbl_lucky_num_cap_, "\xe5\xb9\xb8\xe8\xbf\x90\xe6\x95\xb0");
        }

        {
            lv_obj_t* box = lv_obj_create(lucky_row_);
            lv_obj_set_flex_grow(box, 1);
            StyleFortuneLuckyInnerBox(box);
            fortune_img_slot_match_ = FortuneCreateZodiacIconSlot(box);
            img_match_zodiac_ = lv_image_create(fortune_img_slot_match_);
            lv_obj_set_size(img_match_zodiac_, kFortuneLuckyIconSlotPx, kFortuneLuckyIconSlotPx);
            lv_obj_center(img_match_zodiac_);
            lv_obj_clear_flag(img_match_zodiac_, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_flag(img_match_zodiac_, LV_OBJ_FLAG_HIDDEN);
            ApplyMatchZodiacSlotAndIconStyle(fortune_img_slot_match_, img_match_zodiac_, "");
            lv_obj_t* text_col = lv_obj_create(box);
            lv_obj_set_flex_grow(text_col, 1);
            lv_obj_set_height(text_col, LV_SIZE_CONTENT);
            lv_obj_set_style_bg_opa(text_col, LV_OPA_TRANSP, 0);
            lv_obj_set_style_border_width(text_col, 0, 0);
            lv_obj_set_style_pad_all(text_col, 0, 0);
            lv_obj_set_flex_flow(text_col, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_style_pad_row(text_col, 2, 0);
            lv_obj_set_flex_align(text_col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
            lv_obj_clear_flag(text_col, LV_OBJ_FLAG_SCROLLABLE);
            lbl_match_sign_val_ = lv_label_create(text_col);
            lv_obj_set_width(lbl_match_sign_val_, LV_PCT(100));
            lv_label_set_long_mode(lbl_match_sign_val_, LV_LABEL_LONG_WRAP);
            lv_obj_set_style_text_align(lbl_match_sign_val_, LV_TEXT_ALIGN_LEFT, 0);
            lv_obj_set_style_text_font(lbl_match_sign_val_, body_font, 0);
            lv_obj_set_style_text_color(lbl_match_sign_val_, lv_color_hex(0xFFFFFF), 0);
            lv_label_set_text(lbl_match_sign_val_, "\xe2\x80\x94");
            lbl_match_cap_ = lv_label_create(text_col);
            lv_obj_set_width(lbl_match_cap_, LV_PCT(100));
            lv_obj_set_style_text_align(lbl_match_cap_, LV_TEXT_ALIGN_LEFT, 0);
            lv_obj_set_style_text_font(lbl_match_cap_, body_font, 0);
            lv_obj_set_style_text_color(lbl_match_cap_, lv_color_hex(0x8E8E93), 0);
            lv_label_set_text(lbl_match_cap_, "\xe9\x80\x9f\xe9\x85\x8d\xe6\x98\x9f\xe5\xba\xa7");
        }

        quote_row_ = lv_obj_create(fortune_card_);
        lv_obj_set_width(quote_row_, LV_PCT(100));
        lv_obj_set_height(quote_row_, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(quote_row_, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(quote_row_, 0, 0);
        lv_obj_set_style_pad_all(quote_row_, 0, 0);
        lv_obj_set_style_pad_top(quote_row_, 2, 0);
        lv_obj_set_flex_flow(quote_row_, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(quote_row_, 6, 0);
        lv_obj_clear_flag(quote_row_, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t* quote_title_line = lv_obj_create(quote_row_);
        lv_obj_set_width(quote_title_line, LV_PCT(100));
        lv_obj_set_height(quote_title_line, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(quote_title_line, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(quote_title_line, 0, 0);
        lv_obj_set_style_pad_all(quote_title_line, 0, 0);
        lv_obj_set_flex_flow(quote_title_line, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(quote_title_line, 4, 0);
        lv_obj_set_flex_align(quote_title_line, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_clear_flag(quote_title_line, LV_OBJ_FLAG_SCROLLABLE);

        lbl_quote_mark_l_ = lv_label_create(quote_title_line);
        lv_obj_set_style_text_font(lbl_quote_mark_l_, body_font, 0);
        lv_obj_set_style_text_color(lbl_quote_mark_l_, lv_color_hex(0x636366), 0);
        lv_obj_set_style_transform_scale_x(lbl_quote_mark_l_, 320, 0);
        lv_obj_set_style_transform_scale_y(lbl_quote_mark_l_, 320, 0);
        lv_label_set_text(lbl_quote_mark_l_, "\xe2\x80\x9c");

        lbl_quote_title_ = lv_label_create(quote_title_line);
        lv_obj_set_flex_grow(lbl_quote_title_, 1);
        lv_obj_set_style_text_align(lbl_quote_title_, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_style_text_font(lbl_quote_title_, body_font, 0);
        lv_obj_set_style_text_color(lbl_quote_title_, lv_color_hex(0x8E8E93), 0);
        lv_label_set_text(lbl_quote_title_, "\xe4\xbb\x8a\xe6\x97\xa5\xe4\xb8\x80\xe8\xa8\x80");

        lbl_quote_ = lv_label_create(quote_row_);
        lv_obj_set_width(lbl_quote_, LV_PCT(100));
        lv_label_set_long_mode(lbl_quote_, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(lbl_quote_, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_style_text_font(lbl_quote_, bar_font, 0);
        lv_obj_set_style_text_color(lbl_quote_, lv_color_hex(0xFFFFFF), 0);
        lv_label_set_text(lbl_quote_, "\xe2\x80\x94");

        lv_obj_t* quote_close_line = lv_obj_create(quote_row_);
        lv_obj_set_width(quote_close_line, LV_PCT(100));
        lv_obj_set_height(quote_close_line, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(quote_close_line, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(quote_close_line, 0, 0);
        lv_obj_set_style_pad_all(quote_close_line, 0, 0);
        lv_obj_set_flex_flow(quote_close_line, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(quote_close_line, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER);
        lv_obj_clear_flag(quote_close_line, LV_OBJ_FLAG_SCROLLABLE);

        lbl_quote_mark_r_ = lv_label_create(quote_close_line);
        lv_obj_set_style_text_font(lbl_quote_mark_r_, body_font, 0);
        lv_obj_set_style_text_color(lbl_quote_mark_r_, lv_color_hex(0x636366), 0);
        lv_obj_set_style_transform_scale_x(lbl_quote_mark_r_, 320, 0);
        lv_obj_set_style_transform_scale_y(lbl_quote_mark_r_, 320, 0);
        lv_label_set_text(lbl_quote_mark_r_, "\xe2\x80\x9d");

        clock_timer_ = lv_timer_create(TimeTickCallback, 1000, this);
        UpdateTitleTime();
        UpdateStatusBarTick();

        SetTheme(theme_);

        is_visible_ = true;
        if (auto* lcd = dynamic_cast<LcdDisplay*>(display_)) {
            lcd->RefreshScreenAssumeLvglLocked();
        }
    }

    (void)ScheduleFetchHuangli(epoch);
}
