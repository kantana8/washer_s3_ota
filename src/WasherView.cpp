#include "WasherView.h"
#include "AppConfig.h"
#include "WasherController.h"

#include <WiFi.h>
#include <esp_err.h>
#include <esp_wifi.h>
#include <esp_heap_caps.h>
#include <esp_task_wdt.h>
#include <time.h>

using namespace washerui;

WasherView* WasherView::instance_ = nullptr;

namespace {

lv_obj_t* createWasherMachine(lv_obj_t* parent, int x, int y, int width, int height,
                              uint32_t bodyColor, lv_obj_t** drum) {
  lv_obj_t* body = lv_obj_create(parent);
  lv_obj_set_size(body, width, height);
  lv_obj_set_pos(body, x, y);
  lv_obj_set_style_radius(body, 12, 0);
  lv_obj_set_style_bg_color(body, lv_color_hex(bodyColor), 0);
  lv_obj_set_style_border_width(body, 2, 0);
  lv_obj_set_style_border_color(body, lv_color_hex(0xD5E1E8), 0);
  lv_obj_set_style_shadow_width(body, 12, 0);
  lv_obj_set_style_shadow_opa(body, LV_OPA_20, 0);
  lv_obj_set_style_shadow_ofs_y(body, 5, 0);
  lv_obj_set_style_pad_all(body, 0, 0);
  lv_obj_clear_flag(body, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* panel = lv_obj_create(body);
  lv_obj_set_size(panel, width - 16, 22);
  lv_obj_set_pos(panel, 8, 2);
  lv_obj_set_style_radius(panel, 5, 0);
  lv_obj_set_style_bg_color(panel, lv_color_hex(0x15394E), 0);
  lv_obj_set_style_border_width(panel, 0, 0);
  lv_obj_set_style_pad_all(panel, 0, 0);
  lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* light = lv_obj_create(panel);
  lv_obj_set_size(light, 8, 8);
  lv_obj_align(light, LV_ALIGN_RIGHT_MID, -7, 0);
  lv_obj_set_style_radius(light, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(light, lv_color_hex(0x55E39A), 0);
  lv_obj_set_style_border_width(light, 0, 0);

  *drum = lv_arc_create(body);
  const int drumSize = width - 54;
  lv_obj_set_size(*drum, drumSize, drumSize);
  lv_obj_align(*drum, LV_ALIGN_BOTTOM_MID, 0, -14);
  lv_arc_set_bg_angles(*drum, 0, 360);
  lv_arc_set_angles(*drum, 20, 145);
  lv_obj_set_style_arc_width(*drum, 12, LV_PART_MAIN);
  lv_obj_set_style_arc_color(*drum, lv_color_hex(0xB9CED9), LV_PART_MAIN);
  lv_obj_set_style_arc_width(*drum, 12, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(*drum, lv_color_hex(0x18A7D6), LV_PART_INDICATOR);
  lv_obj_remove_style(*drum, nullptr, LV_PART_KNOB);
  lv_obj_clear_flag(*drum, LV_OBJ_FLAG_CLICKABLE);
  return body;
}

lv_obj_t* createDot(lv_obj_t* parent, int size, uint32_t color) {
  lv_obj_t* dot = lv_obj_create(parent);
  lv_obj_set_size(dot, size, size);
  lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(dot, lv_color_hex(color), 0);
  lv_obj_set_style_border_width(dot, 2, 0);
  lv_obj_set_style_border_color(dot, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_shadow_width(dot, 8, 0);
  lv_obj_set_style_shadow_opa(dot, LV_OPA_30, 0);
  lv_obj_clear_flag(dot, LV_OBJ_FLAG_SCROLLABLE);
  return dot;
}

void popupBounceAnimCb(void* var, int32_t v) {
  lv_obj_set_style_translate_y(static_cast<lv_obj_t*>(var), v, 0);
}

void triggerPopupBounce(lv_obj_t* popup) {
  if (!popup) return;
  lv_anim_del(popup, popupBounceAnimCb);
  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, popup);
  lv_anim_set_values(&a, 28, 0);
  lv_anim_set_time(&a, 340);
  lv_anim_set_path_cb(&a, lv_anim_path_overshoot);
  lv_anim_set_exec_cb(&a, popupBounceAnimCb);
  lv_anim_start(&a);
}

float distToSegment(float px, float py, float ax, float ay, float bx, float by) {
  const float vx = bx - ax;
  const float vy = by - ay;
  const float wx = px - ax;
  const float wy = py - ay;
  const float c1 = wx * vx + wy * vy;
  if (c1 <= 0.0f) return hypotf(px - ax, py - ay);
  const float c2 = vx * vx + vy * vy;
  if (c2 <= c1) return hypotf(px - bx, py - by);
  const float b = c1 / c2;
  return hypotf(px - (ax + b * vx), py - (ay + b * vy));
}

uint8_t sdfAlpha(float signedDist) {
  // signedDist < 0 means inside shape; smooth 1.4px anti-aliased edge
  if (signedDist <= -0.7f) return 255;
  if (signedDist >= 0.7f) return 0;
  return static_cast<uint8_t>((0.7f - signedDist) * (255.0f / 1.4f));
}

void createTempBadgeIcon(lv_obj_t* btn, uint8_t opt) {
  // Smart Home Water Wave Card (138x162 px interior of 142x166 button)
  // Top half is completely clean for crisp typography; bottom half features Double Layered Water Waves,
  // splashing mini droplets, and rising glossy water bubbles clipped to the button's rounded corners.
  constexpr int kW = 138;
  constexpr int kH = 162;
  static uint8_t* iconBuf[3] = {nullptr, nullptr, nullptr};
  static lv_img_dsc_t iconDsc[3];
  static bool initialized = false;

  if (!initialized) {
    initialized = true;
    const float cx = (kW - 1) * 0.5f;
    const float cy = (kH - 1) * 0.5f;
    const float cornerR = 10.0f;

    const struct {
      // Back wave (lighter luminous layer)
      uint8_t w1R, w1G, w1B;
      // Front wave gradient (vivid top to rich bottom)
      uint8_t w2TopR, w2TopG, w2TopB;
      uint8_t w2BotR, w2BotG, w2BotB;
      // Foam crest highlight color
      uint8_t crR, crG, crB;
      // Wave phase offsets so each card feels lively
      float phase1, phase2;
    } pal[3] = {
      // 1: COLD (Button #1A8CFF) -> Ice-Aqua back wave + Deep Azure front wave
      {0x68, 0xBC, 0xFF,  0x05, 0x72, 0xEB,  0x00, 0x51, 0xC4,  0xBF, 0xE4, 0xFF,  0.4f, 1.1f},
      // 2: WARM (Button #FEBD3B) -> Sunny-Cream back wave + Vivid Amber front wave
      {0xFF, 0xDA, 0x7A,  0xF5, 0x9E, 0x0B,  0xD9, 0x77, 0x06,  0xFF, 0xF0, 0xC4,  1.2f, 0.3f},
      // 3: HOT  (Button #FF5522) -> Coral-Peach back wave + Vivid Vermilion front wave
      {0xFF, 0x8C, 0x66,  0xEC, 0x3A, 0x00,  0xC6, 0x22, 0x00,  0xFF, 0xD2, 0xC2,  0.0f, 0.8f}
    };

    const struct {
      float bx, by, br;
    } bubbles[4] = {
      {30.0f, 136.0f, 5.5f},
      {58.0f, 147.0f, 3.6f},
      {88.0f, 132.0f, 6.5f},
      {112.0f, 144.0f, 4.2f}
    };

    // Helper lambda for mini splash droplet SDF
    auto dropletSdf = [](float px, float py, float dcx, float dTipY, float dJoinY, float dRx, float dRy) -> float {
      const float dx = px - dcx;
      if (py < dTipY) return hypotf(dx, py - dTipY);
      if (py <= dJoinY) {
        const float u = (py - dTipY) / (dJoinY - dTipY);
        const float halfW = dRx * powf(sinf(u * 1.5707963f), 1.15f);
        return (fabsf(dx) - halfW) * 0.88f;
      }
      const float dy = py - dJoinY;
      return (hypotf(dx / dRx, dy / dRy) - 1.0f) * dRy;
    };

    for (uint8_t o = 1; o <= 3; ++o) {
      const size_t bufBytes = static_cast<size_t>(kW) * kH * LV_IMG_PX_SIZE_ALPHA_BYTE;
      uint8_t* dst = static_cast<uint8_t*>(heap_caps_malloc(bufBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
      if (!dst) {
        dst = static_cast<uint8_t*>(malloc(bufBytes));
      }
      iconBuf[o - 1] = dst;
      if (!dst) continue;

      const auto& p = pal[o - 1];
      for (int y = 0; y < kH; ++y) {
        for (int x = 0; x < kW; ++x) {
          // Rounded rectangle clip mask matching button interior
          const float qx = fabsf(x - cx) - (kW * 0.5f - cornerR);
          const float qy = fabsf(y - cy) - (kH * 0.5f - cornerR);
          const float boxDist = hypotf(fmaxf(qx, 0.0f), fmaxf(qy, 0.0f)) + fminf(fmaxf(qx, qy), 0.0f) - cornerR;

          uint8_t outAlpha = 0;
          uint8_t rCol = p.w1R;
          uint8_t gCol = p.w1G;
          uint8_t bCol = p.w1B;

          if (boxDist < 0.7f && y >= 72) {
            const uint8_t clipCov = sdfAlpha(boxDist);

            // Wave 1 (back wave: higher, lighter luminous crest)
            const float yW1 = 96.5f + 6.5f * sinf(x * 0.048f + p.phase1) + 2.0f * cosf(x * 0.095f);
            const float dW1 = yW1 - y; // negative inside wave 1

            // Wave 2 (front wave: lower, deeper vivid gradient + foam crest)
            const float yW2 = 109.5f + 7.0f * cosf(x * 0.045f + p.phase2) + 2.2f * sinf(x * 0.090f);
            const float dW2 = yW2 - y; // negative inside wave 2

            float accAlpha = 0.0f;
            float accR = p.w1R, accG = p.w1G, accB = p.w1B;

            // 1) Back wave fill
            if (dW1 < 0.7f) {
              const float cov1 = sdfAlpha(dW1) / 255.0f;
              accAlpha = cov1 * 175.0f;
              accR = p.w1R;
              accG = p.w1G;
              accB = p.w1B;
            }

            // 2) Cute splashing mini water droplets just above the waves
            const float drop1 = dropletSdf(x, y, 110.0f, 75.0f, 85.0f, 5.2f, 5.2f);
            const float drop2 = dropletSdf(x, y, 25.0f, 81.0f, 88.5f, 3.8f, 3.8f);
            const float dDrop = fminf(drop1, drop2);
            if (dDrop < 0.7f) {
              const float dCov = sdfAlpha(dDrop) / 255.0f;
              const float dA = dCov * 210.0f;
              accR = p.crR;
              accG = p.crG;
              accB = p.crB;
              accAlpha = fmaxf(accAlpha, dA);
            }

            // 3) Front wave fill + foam crest
            if (dW2 < 0.7f) {
              const float cov2 = sdfAlpha(dW2) / 255.0f;
              float wt = (y - 102.0f) / (kH - 102.0f);
              if (wt < 0.0f) wt = 0.0f;
              if (wt > 1.0f) wt = 1.0f;

              float fR = p.w2TopR + (static_cast<int>(p.w2BotR) - p.w2TopR) * wt;
              float fG = p.w2TopG + (static_cast<int>(p.w2BotG) - p.w2TopG) * wt;
              float fB = p.w2TopB + (static_cast<int>(p.w2BotB) - p.w2TopB) * wt;

              // Bright foam crest along top edge of front wave (1.6px)
              const float crestDist = fabsf(dW2 + 0.8f) - 0.8f;
              if (crestDist < 0.7f) {
                const float cMix = (sdfAlpha(crestDist) / 255.0f) * 0.75f;
                fR = fR * (1.0f - cMix) + p.crR * cMix;
                fG = fG * (1.0f - cMix) + p.crG * cMix;
                fB = fB * (1.0f - cMix) + p.crB * cMix;
              }

              // Rising glossy bubbles inside front wave
              for (int b = 0; b < 4; ++b) {
                const float bDist = hypotf(x - bubbles[b].bx, y - bubbles[b].by) - bubbles[b].br;
                if (bDist < 0.7f) {
                  const float bFillCov = sdfAlpha(bDist) / 255.0f;
                  const float bRimCov = sdfAlpha(fabsf(bDist + 0.65f) - 0.65f) / 255.0f;
                  const float wMix = bFillCov * 0.20f + bRimCov * 0.55f;
                  fR = fR * (1.0f - wMix) + 255.0f * wMix;
                  fG = fG * (1.0f - wMix) + 255.0f * wMix;
                  fB = fB * (1.0f - wMix) + 255.0f * wMix;
                }
              }

              const float frontA = 238.0f;
              accR = accR * (1.0f - cov2) + fR * cov2;
              accG = accG * (1.0f - cov2) + fG * cov2;
              accB = accB * (1.0f - cov2) + fB * cov2;
              accAlpha = accAlpha * (1.0f - cov2) + frontA * cov2;
            }

            rCol = static_cast<uint8_t>(accR);
            gCol = static_cast<uint8_t>(accG);
            bCol = static_cast<uint8_t>(accB);
            outAlpha = static_cast<uint8_t>(( static_cast<uint16_t>(accAlpha) * clipCov) / 255U);
          }

          const lv_color_t c = lv_color_make(rCol, gCol, bCol);
          const auto* cBytes = reinterpret_cast<const uint8_t*>(&c);
          const size_t idx = static_cast<size_t>((y * kW + x) * 3);
          dst[idx + 0] = cBytes[0];
          dst[idx + 1] = cBytes[1];
          dst[idx + 2] = outAlpha;
        }
      }

      iconDsc[o - 1].header.cf = LV_IMG_CF_TRUE_COLOR_ALPHA;
      iconDsc[o - 1].header.always_zero = 0;
      iconDsc[o - 1].header.reserved = 0;
      iconDsc[o - 1].header.w = kW;
      iconDsc[o - 1].header.h = kH;
      iconDsc[o - 1].data_size = bufBytes;
      iconDsc[o - 1].data = dst;
    }
  }

  const uint8_t idx = (opt >= 1 && opt <= 3) ? (opt - 1) : 0;
  if (!iconBuf[idx]) return;
  lv_obj_t* img = lv_img_create(btn);
  lv_img_set_src(img, &iconDsc[idx]);
  lv_obj_align(img, LV_ALIGN_CENTER, 0, 0);
  lv_obj_clear_flag(img, LV_OBJ_FLAG_CLICKABLE);
}

volatile bool g_bootChimeDone = true;

void bootChimeTask(void* /*param*/) {
  // Unhurried 5-note startup chime on Core 0 (6144-byte stack) synced with E - P - A - Y reveal
  vTaskDelay(pdMS_TO_TICKS(250));
  washerui::App.playSpeakerBeep(523, 95);   // C5 ("E" at 250ms)
  vTaskDelay(pdMS_TO_TICKS(245));
  washerui::App.playSpeakerBeep(659, 95);   // E5 ("P" at 650ms)
  vTaskDelay(pdMS_TO_TICKS(245));
  washerui::App.playSpeakerBeep(784, 95);   // G5 ("A" at 1050ms)
  vTaskDelay(pdMS_TO_TICKS(245));
  washerui::App.playSpeakerBeep(1047, 130); // C6 ("Y" at 1450ms)
  vTaskDelay(pdMS_TO_TICKS(60));
  washerui::App.playSpeakerBeep(1319, 220); // E6 (Warm harmonic finish)
  g_bootChimeDone = true;
  vTaskDelete(nullptr);
}

struct PromoThemePalette {
  uint32_t bg;
  uint32_t border;
  uint32_t badgeBg;
  uint32_t badgeText;
  uint32_t text;
};

const PromoThemePalette& getPromoThemePalette(uint8_t themeId) {
  static const PromoThemePalette kPromoThemes[4] = {
    {0x1D4ED8, 0x93C5FD, 0xFACC15, 0x0F172A, 0xFFFFFF}, // 0: royal (Style A: Royal Blue & Neon Gold + legacy amber)
    {0xB91C1C, 0xFCA5A5, 0xFEF08A, 0x7F1D1D, 0xFFFFFF}, // 1: red
    {0x047857, 0x6EE7B7, 0xFDE047, 0x064E3B, 0xFFFFFF}, // 2: emerald
    {0x6D28D9, 0xC4B5FD, 0xFDE047, 0x2E1065, 0xFFFFFF}, // 3: purple
  };
  return kPromoThemes[(themeId < 4) ? themeId : 0];
}

// Keep badge 100% ASCII for lv_font_montserrat_14 (strips non-ASCII; optionally trims " LAK" for narrow pills)
void formatAsciiPromoBadge(const PromoState& promo, char* out, size_t outSz, bool compact = false) {
  if (!out || outSz == 0) return;
  size_t j = 0;
  for (size_t i = 0; promo.badge[i] != '\0' && j + 1 < outSz; ++i) {
    const uint8_t c = static_cast<uint8_t>(promo.badge[i]);
    if (c >= 0x20 && c <= 0x7E) {
      out[j++] = static_cast<char>(c);
    }
  }
  while (j > 0 && out[j - 1] == ' ') --j;
  out[j] = '\0';
  if (compact && j > 4 && strcmp(out + j - 4, " LAK") == 0) {
    j -= 4;
    while (j > 0 && out[j - 1] == ' ') --j;
    out[j] = '\0';
  }
  if (j == 0) {
    strncpy(out, "PROMO", outSz - 1);
    out[outSz - 1] = '\0';
  }
}

bool hasSlotPromoDiscount(const PromoState& promo, uint8_t slotIdx, uint32_t effectivePrice, uint32_t* outBasePrice = nullptr) {
  if (!promo.active || slotIdx >= 4) return false;
  const uint32_t bp = promo.basePrice[slotIdx];
  const uint32_t pp = (promo.promoPrice[slotIdx] > 0) ? promo.promoPrice[slotIdx] : effectivePrice;
  if (bp > 0 && pp > 0 && pp < bp) {
    if (outBasePrice) *outBasePrice = bp;
    return true;
  }
  return false;
}

}  // namespace

void WasherView::begin(AppSettings& settings, WasherViewListener& listener) {
  instance_ = this;
  settings_ = &settings;
  listener_ = &listener;
  deviceMode_ = settings.deviceMode;
  vendingAmount_ = settings.vendingInitial ? settings.vendingInitial : 10000;
  customAmount_ = vendingAmount_;
  buildPages();
  buildDryerGroup();
  buildSingleDryerGroup();
  buildVendingGroup();
  buildSelectBankPage();
  buildPinPage();
  buildSettings();
  buildWifiScanPage();
  refreshSelectModeLayout();
  refreshPromoUi();
  show(Page::Home);
  playBootSplash();
  imageSwapAt_ = millis() + 4000;
}

void WasherView::playBootSplash() {
  lv_obj_t* topLayer = lv_layer_top();
  lv_obj_t* splash = lv_obj_create(topLayer);
  lv_obj_set_size(splash, 480, 320);
  lv_obj_set_pos(splash, 0, 0);
  lv_obj_set_style_radius(splash, 0, 0);
  lv_obj_set_style_border_width(splash, 0, 0);
  lv_obj_set_style_pad_all(splash, 0, 0);
  lv_obj_set_style_bg_color(splash, lv_color_hex(0x081526), 0);
  lv_obj_set_style_bg_grad_color(splash, lv_color_hex(0x0E2747), 0);
  lv_obj_set_style_bg_grad_dir(splash, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_bg_opa(splash, LV_OPA_COVER, 0);
  lv_obj_clear_flag(splash, LV_OBJ_FLAG_SCROLLABLE);

  // Subtle decorative top & bottom frame lines (never overlapping text or cards)
  lv_obj_t* topAccent = lv_obj_create(splash);
  lv_obj_set_size(topAccent, 480, 4);
  lv_obj_align(topAccent, LV_ALIGN_TOP_MID, 0, 0);
  lv_obj_set_style_radius(topAccent, 0, 0);
  lv_obj_set_style_border_width(topAccent, 0, 0);
  lv_obj_set_style_bg_color(topAccent, lv_color_hex(0x00E5FF), 0);
  lv_obj_set_style_bg_grad_color(topAccent, lv_color_hex(0x10B981), 0);
  lv_obj_set_style_bg_grad_dir(topAccent, LV_GRAD_DIR_HOR, 0);
  lv_obj_clear_flag(topAccent, LV_OBJ_FLAG_SCROLLABLE);

  // Zone 1 (y = 44..132): 4 clean 3D letter cards [ E ] [ P ] [ A ] [ Y ] with zero background clutter
  const char* letters[4] = {"E", "P", "A", "Y"};
  const uint32_t tileBgTop[4] = {0xFF5522, 0x1A8CFF, 0x10B981, 0xFEBD3B};
  const uint32_t tileBgBot[4] = {0xD93400, 0x005EC4, 0x059669, 0xD97706};
  lv_obj_t* tiles[4] = {};
  lv_obj_t* dots[4] = {};
  bool tileShown[4] = {false, false, false, false};

  for (int i = 0; i < 4; ++i) {
    tiles[i] = lv_obj_create(splash);
    lv_obj_set_size(tiles[i], 76, 86);
    lv_obj_set_pos(tiles[i], 72 + i * 88, 42);
    lv_obj_set_style_radius(tiles[i], 16, 0);
    lv_obj_set_style_bg_color(tiles[i], lv_color_hex(tileBgTop[i]), 0);
    lv_obj_set_style_bg_grad_color(tiles[i], lv_color_hex(tileBgBot[i]), 0);
    lv_obj_set_style_bg_grad_dir(tiles[i], LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(tiles[i], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(tiles[i], 2, 0);
    lv_obj_set_style_border_color(tiles[i], lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(tiles[i], LV_OPA_80, 0);
    lv_obj_set_style_pad_all(tiles[i], 0, 0);
    lv_obj_clear_flag(tiles[i], LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* lbl = lv_label_create(tiles[i]);
    lv_label_set_text(lbl, letters[i]);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(lbl);

    lv_obj_add_flag(tiles[i], LV_OBJ_FLAG_HIDDEN);

    // 4 indicator dots at the bottom that light up with each letter
    dots[i] = lv_obj_create(splash);
    lv_obj_set_size(dots[i], 10, 10);
    lv_obj_set_pos(dots[i], 198 + i * 25, 286);
    lv_obj_set_style_radius(dots[i], LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dots[i], lv_color_hex(0x1E3A5F), 0);
    lv_obj_set_style_border_width(dots[i], 0, 0);
    lv_obj_clear_flag(dots[i], LV_OBJ_FLAG_SCROLLABLE);
  }

  // Zone 2 (y = 148..224): Dedicated clean typography zone (no background shapes behind text!)
  lv_obj_t* engSub = lv_label_create(splash);
  lv_label_set_text(engSub, "SMART LAUNDRY PAYMENT");
  lv_obj_set_style_text_font(engSub, &lv_font_montserrat_20, 0);
  lv_obj_set_style_text_color(engSub, lv_color_hex(0x38BDF8), 0);
  lv_obj_align(engSub, LV_ALIGN_TOP_MID, 0, 150);
  lv_obj_add_flag(engSub, LV_OBJ_FLAG_HIDDEN);

  lv_obj_t* divider = lv_obj_create(splash);
  lv_obj_set_size(divider, 220, 2);
  lv_obj_align(divider, LV_ALIGN_TOP_MID, 0, 180);
  lv_obj_set_style_bg_color(divider, lv_color_hex(0x1E4976), 0);
  lv_obj_set_style_border_width(divider, 0, 0);
  lv_obj_clear_flag(divider, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(divider, LV_OBJ_FLAG_HIDDEN);

  lv_obj_t* laoSub = lv_label_create(splash);
  lv_label_set_text(laoSub, shapeLaoText("ລະບົບຊຳລະເງິນເຄື່ອງຊັກຜ້າອັດຕະໂນມັດ").c_str());
  lv_obj_set_style_text_font(laoSub, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(laoSub, lv_color_hex(0xFFFFFF), 0);
  lv_obj_align(laoSub, LV_ALIGN_TOP_MID, 0, 190);
  lv_obj_add_flag(laoSub, LV_OBJ_FLAG_HIDDEN);

  // Zone 3 (y = 248..260): Smooth progress bar
  lv_obj_t* bar = lv_bar_create(splash);
  lv_obj_set_size(bar, 280, 10);
  lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 250);
  lv_bar_set_range(bar, 0, 100);
  lv_bar_set_value(bar, 0, LV_ANIM_OFF);
  lv_obj_set_style_radius(bar, 5, LV_PART_MAIN);
  lv_obj_set_style_bg_color(bar, lv_color_hex(0x163254), LV_PART_MAIN);
  lv_obj_set_style_radius(bar, 5, LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(bar, lv_color_hex(0x00E5FF), LV_PART_INDICATOR);
  lv_obj_set_style_bg_grad_color(bar, lv_color_hex(0x10B981), LV_PART_INDICATOR);
  lv_obj_set_style_bg_grad_dir(bar, LV_GRAD_DIR_HOR, LV_PART_INDICATOR);

  // Start non-blocking chime task on Core 0 with generous 6144-byte stack
  g_bootChimeDone = false;
  xTaskCreatePinnedToCore(bootChimeTask, "bootChime", 6144, nullptr, 2, nullptr, 0);

  const uint32_t startMs = millis();
  constexpr uint32_t kSplashDurationMs = 3600; // Unhurried 3.6 seconds total
  const uint32_t revealTimes[4] = {250, 650, 1050, 1450};
  bool subShown = false;

  while (true) {
    esp_task_wdt_reset();
    const uint32_t elapsed = millis() - startMs;
    if (elapsed >= kSplashDurationMs && g_bootChimeDone) {
      break;
    }

    // Pop in E - P - A - Y tiles one by one (every 400ms)
    for (int i = 0; i < 4; ++i) {
      if (!tileShown[i] && elapsed >= revealTimes[i]) {
        tileShown[i] = true;
        lv_obj_clear_flag(tiles[i], LV_OBJ_FLAG_HIDDEN);
        triggerPopupBounce(tiles[i]);
        lv_obj_set_style_bg_color(dots[i], lv_color_hex(tileBgTop[i]), 0);
      }
    }

    // Reveal clean subtitles below the cards after 'Y' appears
    if (!subShown && elapsed >= 1500) {
      subShown = true;
      lv_obj_clear_flag(engSub, LV_OBJ_FLAG_HIDDEN);
      lv_obj_clear_flag(divider, LV_OBJ_FLAG_HIDDEN);
      lv_obj_clear_flag(laoSub, LV_OBJ_FLAG_HIDDEN);
      triggerPopupBounce(engSub);
      triggerPopupBounce(laoSub);
    }

    int pct = static_cast<int>((elapsed * 100U) / 3000U);
    if (pct > 100) pct = 100;
    lv_bar_set_value(bar, pct, LV_ANIM_OFF);

    washerui::App.update();
    delay(10);
  }

  // Clean up all splash objects so 0 bytes of RAM remain used after boot
  for (int i = 0; i < 4; ++i) {
    lv_anim_del(tiles[i], popupBounceAnimCb);
  }
  lv_anim_del(engSub, popupBounceAnimCb);
  lv_anim_del(laoSub, popupBounceAnimCb);
  lv_obj_del(splash);
}

void WasherView::configurePage(Rect& page, uint32_t color) {
  page.size(480, 320);
  page.position(0, 0);
  page.color(color);
  page.radius(0);
  page.border(0, color);
  page.padding(0, 0, 0, 0);
}

void WasherView::buildPages() {
  configurePage(home_, 0xD4EBFD); // Light blue background
  homeImage_.parent(home_);
  homeImage_.align(Align::Center, 0, 5);
  homeImage_.clickable(true).onClicked(optionClicked, nullptr);

  // Top-center live current time pill on Home page
  homeClockPill_ = lv_obj_create(home_.native());
  lv_obj_set_size(homeClockPill_, 86, 22);
  lv_obj_align(homeClockPill_, LV_ALIGN_TOP_MID, 0, 2);
  lv_obj_set_style_radius(homeClockPill_, 11, 0);
  lv_obj_set_style_bg_color(homeClockPill_, lv_color_hex(0x0B2239), 0);
  lv_obj_set_style_bg_opa(homeClockPill_, LV_OPA_50, 0);
  lv_obj_set_style_border_width(homeClockPill_, 1, 0);
  lv_obj_set_style_border_color(homeClockPill_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_border_opa(homeClockPill_, LV_OPA_50, 0);
  lv_obj_set_style_pad_all(homeClockPill_, 0, 0);
  lv_obj_clear_flag(homeClockPill_, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_clear_flag(homeClockPill_, LV_OBJ_FLAG_CLICKABLE);

  homeClockLabel_ = lv_label_create(homeClockPill_);
  lv_label_set_text(homeClockLabel_, "--:--");
  lv_obj_set_style_text_font(homeClockLabel_, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(homeClockLabel_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_center(homeClockLabel_);

  // Bottom Promo Banner on Page::Home (kept ALWAYS hidden per user design so Page::Home stays 100% clean)
  homePromoBar_ = lv_obj_create(home_.native());
  lv_obj_set_size(homePromoBar_, 464, 32);
  lv_obj_set_pos(homePromoBar_, 8, 284);
  lv_obj_set_style_radius(homePromoBar_, 10, 0);
  lv_obj_set_style_bg_color(homePromoBar_, lv_color_hex(0x1D4ED8), 0);
  lv_obj_set_style_bg_opa(homePromoBar_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(homePromoBar_, 2, 0);
  lv_obj_set_style_border_color(homePromoBar_, lv_color_hex(0x93C5FD), 0);
  lv_obj_set_style_shadow_width(homePromoBar_, 0, 0);
  lv_obj_set_style_pad_all(homePromoBar_, 0, 0);
  lv_obj_set_style_clip_corner(homePromoBar_, true, 0);
  lv_obj_clear_flag(homePromoBar_, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

  homePromoBadge_ = lv_obj_create(homePromoBar_);
  lv_obj_set_size(homePromoBadge_, 92, 22);
  lv_obj_align(homePromoBadge_, LV_ALIGN_LEFT_MID, 5, 0);
  lv_obj_set_style_radius(homePromoBadge_, 6, 0);
  lv_obj_set_style_bg_color(homePromoBadge_, lv_color_hex(0xFACC15), 0);
  lv_obj_set_style_bg_opa(homePromoBadge_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(homePromoBadge_, 0, 0);
  lv_obj_set_style_pad_all(homePromoBadge_, 0, 0);
  lv_obj_clear_flag(homePromoBadge_, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

  homePromoBadgeLabel_ = lv_label_create(homePromoBadge_);
  lv_label_set_text(homePromoBadgeLabel_, "PROMO");
  lv_obj_set_style_text_font(homePromoBadgeLabel_, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(homePromoBadgeLabel_, lv_color_hex(0x0F172A), 0);
  lv_obj_center(homePromoBadgeLabel_);

  homePromoText_ = lv_label_create(homePromoBar_);
  lv_label_set_text(homePromoText_, "");
  lv_obj_set_width(homePromoText_, 350);
  lv_label_set_long_mode(homePromoText_, LV_LABEL_LONG_SCROLL_CIRCULAR);
  lv_obj_set_style_anim_speed(homePromoText_, 35, 0);
  lv_obj_set_style_text_font(homePromoText_, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(homePromoText_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_align(homePromoText_, LV_ALIGN_LEFT_MID, 103, 0);
  lv_obj_clear_flag(homePromoText_, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_flag(homePromoBar_, LV_OBJ_FLAG_HIDDEN);

  // Custom vector WiFi icon container (extreme top right corner, balanced & unclipped)
  lv_obj_t* topLayer = lv_layer_top();

  wifiCont_ = lv_obj_create(topLayer);
  lv_obj_set_size(wifiCont_, 20, 15);
  lv_obj_align(wifiCont_, LV_ALIGN_TOP_RIGHT, -3, 3);
  lv_obj_set_style_bg_opa(wifiCont_, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(wifiCont_, 0, 0);
  lv_obj_set_style_pad_all(wifiCont_, 0, 0);
  lv_obj_add_flag(wifiCont_, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  lv_obj_clear_flag(wifiCont_, LV_OBJ_FLAG_SCROLLABLE);

  wifiDot_ = lv_obj_create(wifiCont_);
  lv_obj_set_size(wifiDot_, 3, 3);
  lv_obj_set_pos(wifiDot_, 9, 11);
  lv_obj_set_style_radius(wifiDot_, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(wifiDot_, lv_color_hex(0xE85D55), 0); // Default red
  lv_obj_set_style_bg_opa(wifiDot_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(wifiDot_, 0, 0);
  lv_obj_clear_flag(wifiDot_, LV_OBJ_FLAG_SCROLLABLE);

  for (uint8_t i = 0; i < 3; ++i) {
    wifiArcs_[i] = lv_arc_create(wifiCont_);
    const int size = 10 + i * 6; // Sizes: 10, 16, 22 (cleanly spaced concentric arcs around center 10,13)
    lv_obj_set_size(wifiArcs_[i], size, size);
    lv_obj_set_pos(wifiArcs_[i], 10 - (size / 2), 13 - (size / 2));
    lv_arc_set_bg_angles(wifiArcs_[i], 225, 315);
    lv_arc_set_angles(wifiArcs_[i], 225, 315);
    lv_obj_set_style_arc_width(wifiArcs_[i], 2, LV_PART_MAIN);
    lv_obj_set_style_arc_width(wifiArcs_[i], 2, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(wifiArcs_[i], lv_color_hex(0xE85D55), LV_PART_INDICATOR); // Default red
    lv_obj_set_style_arc_opa(wifiArcs_[i], LV_OPA_TRANSP, LV_PART_MAIN); // Hide background arc
    lv_obj_remove_style(wifiArcs_[i], nullptr, LV_PART_KNOB);
    lv_obj_clear_flag(wifiArcs_[i], LV_OBJ_FLAG_CLICKABLE);
  }

  // Custom vector Globe icon (bottom-aligned at y=17 with WiFi dot, spaced cleanly to the left)
  netGlobe_ = lv_obj_create(topLayer);
  lv_obj_set_size(netGlobe_, 13, 13);
  lv_obj_align(netGlobe_, LV_ALIGN_TOP_RIGHT, -27, 4);
  lv_obj_set_style_radius(netGlobe_, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_opa(netGlobe_, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(netGlobe_, 2, 0);
  lv_obj_set_style_border_color(netGlobe_, lv_color_hex(0xFFFFFF), 0); // Default white
  lv_obj_set_style_pad_all(netGlobe_, 0, 0);
  lv_obj_clear_flag(netGlobe_, LV_OBJ_FLAG_SCROLLABLE);

  netGlobeVLine_ = lv_obj_create(netGlobe_);
  lv_obj_set_size(netGlobeVLine_, 5, 11);
  lv_obj_align(netGlobeVLine_, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_radius(netGlobeVLine_, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_opa(netGlobeVLine_, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(netGlobeVLine_, 1, 0);
  lv_obj_set_style_border_color(netGlobeVLine_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_clear_flag(netGlobeVLine_, LV_OBJ_FLAG_SCROLLABLE);

  netGlobeHLine_ = lv_obj_create(netGlobe_);
  lv_obj_set_size(netGlobeHLine_, 9, 1);
  lv_obj_align(netGlobeHLine_, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(netGlobeHLine_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_bg_opa(netGlobeHLine_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(netGlobeHLine_, 0, 0);
  lv_obj_clear_flag(netGlobeHLine_, LV_OBJ_FLAG_SCROLLABLE);

  secretArea_ = lv_obj_create(topLayer);
  lv_obj_set_size(secretArea_, 50, 50);
  lv_obj_align(secretArea_, LV_ALIGN_TOP_RIGHT, 0, 0);
  lv_obj_set_style_bg_opa(secretArea_, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_opa(secretArea_, LV_OPA_TRANSP, 0);
  lv_obj_set_style_shadow_opa(secretArea_, LV_OPA_TRANSP, 0);
  lv_obj_clear_flag(secretArea_, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_event_cb(secretArea_, secretEvent, LV_EVENT_ALL, this);

  // Dimmed Backdrop Overlay for top-layer popups (Reset & OTA)
  popupBackdrop_ = lv_obj_create(topLayer);
  lv_obj_set_size(popupBackdrop_, 480, 320);
  lv_obj_set_pos(popupBackdrop_, 0, 0);
  lv_obj_set_style_radius(popupBackdrop_, 0, 0);
  lv_obj_set_style_bg_color(popupBackdrop_, lv_color_hex(0x06101A), 0);
  lv_obj_set_style_bg_opa(popupBackdrop_, LV_OPA_60, 0);
  lv_obj_set_style_border_width(popupBackdrop_, 0, 0);
  lv_obj_clear_flag(popupBackdrop_, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(popupBackdrop_, LV_OBJ_FLAG_HIDDEN);

  // Reset Screen Popup (shown when remote stop / screen reset command is received)
  resetPopup_ = lv_obj_create(topLayer);
  lv_obj_set_size(resetPopup_, 336, 176);
  lv_obj_align(resetPopup_, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(resetPopup_, lv_color_hex(0x162536), 0);
  lv_obj_set_style_bg_grad_color(resetPopup_, lv_color_hex(0x0D1722), 0);
  lv_obj_set_style_bg_grad_dir(resetPopup_, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_border_color(resetPopup_, lv_color_hex(0x12B76A), 0);
  lv_obj_set_style_border_width(resetPopup_, 2, 0);
  lv_obj_set_style_radius(resetPopup_, 16, 0);
  lv_obj_set_style_shadow_width(resetPopup_, 32, 0);
  lv_obj_set_style_shadow_color(resetPopup_, lv_color_hex(0x000000), 0);
  lv_obj_set_style_shadow_opa(resetPopup_, LV_OPA_80, 0);
  lv_obj_set_style_pad_all(resetPopup_, 0, 0);
  lv_obj_clear_flag(resetPopup_, LV_OBJ_FLAG_SCROLLABLE);

  // Animated spinning outer ring + inner emerald icon badge
  lv_obj_t* resetSpinner = lv_spinner_create(resetPopup_, 900, 75);
  lv_obj_set_size(resetSpinner, 62, 62);
  lv_obj_align(resetSpinner, LV_ALIGN_TOP_MID, 0, 14);
  lv_obj_set_style_arc_color(resetSpinner, lv_color_hex(0x12B76A), LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(resetSpinner, lv_color_hex(0x22384D), LV_PART_MAIN);
  lv_obj_set_style_arc_width(resetSpinner, 4, LV_PART_INDICATOR);
  lv_obj_set_style_arc_width(resetSpinner, 4, LV_PART_MAIN);

  lv_obj_t* resetBadge = lv_obj_create(resetPopup_);
  lv_obj_set_size(resetBadge, 44, 44);
  lv_obj_align(resetBadge, LV_ALIGN_TOP_MID, 0, 23);
  lv_obj_set_style_radius(resetBadge, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(resetBadge, lv_color_hex(0x12B76A), 0);
  lv_obj_set_style_border_width(resetBadge, 0, 0);
  lv_obj_set_style_pad_all(resetBadge, 0, 0);
  lv_obj_clear_flag(resetBadge, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* resetIcon = lv_label_create(resetBadge);
  lv_label_set_text(resetIcon, LV_SYMBOL_REFRESH);
  lv_obj_set_style_text_color(resetIcon, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_text_font(resetIcon, &lv_font_montserrat_28, 0);
  lv_obj_center(resetIcon);

  lv_obj_t* resetTitle = lv_label_create(resetPopup_);
  lv_label_set_text(resetTitle, shapeLaoText("ຣີເຊັດໜ້າຈໍ").c_str());
  lv_obj_set_style_text_color(resetTitle, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_text_font(resetTitle, &notosanslao_shaped_25, 0);
  lv_obj_align(resetTitle, LV_ALIGN_TOP_MID, 0, 84);

  lv_obj_t* resetSub = lv_label_create(resetPopup_);
  lv_label_set_text(resetSub, "Screen Resetting...");
  lv_obj_set_style_text_color(resetSub, lv_color_hex(0x52D3A5), 0);
  lv_obj_set_style_text_font(resetSub, &lv_font_montserrat_14, 0);
  lv_obj_align(resetSub, LV_ALIGN_TOP_MID, 0, 128);

  lv_obj_add_flag(resetPopup_, LV_OBJ_FLAG_HIDDEN);

  // Remote OTA Update Popup (shown during Cloud firmware download)
  otaPopup_ = lv_obj_create(topLayer);
  lv_obj_set_size(otaPopup_, 390, 238);
  lv_obj_align(otaPopup_, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(otaPopup_, lv_color_hex(0x101E2E), 0);
  lv_obj_set_style_bg_grad_color(otaPopup_, lv_color_hex(0x09131E), 0);
  lv_obj_set_style_bg_grad_dir(otaPopup_, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_border_color(otaPopup_, lv_color_hex(0x38BDF8), 0);
  lv_obj_set_style_border_width(otaPopup_, 2, 0);
  lv_obj_set_style_radius(otaPopup_, 18, 0);
  lv_obj_set_style_shadow_width(otaPopup_, 40, 0);
  lv_obj_set_style_shadow_color(otaPopup_, lv_color_hex(0x000000), 0);
  lv_obj_set_style_shadow_opa(otaPopup_, LV_OPA_90, 0);
  lv_obj_set_style_pad_all(otaPopup_, 0, 0);
  lv_obj_clear_flag(otaPopup_, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* otaSpinner = lv_spinner_create(otaPopup_, 1000, 70);
  lv_obj_set_size(otaSpinner, 56, 56);
  lv_obj_align(otaSpinner, LV_ALIGN_TOP_MID, 0, 12);
  lv_obj_set_style_arc_color(otaSpinner, lv_color_hex(0x38BDF8), LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(otaSpinner, lv_color_hex(0x1E293B), LV_PART_MAIN);
  lv_obj_set_style_arc_width(otaSpinner, 4, LV_PART_INDICATOR);
  lv_obj_set_style_arc_width(otaSpinner, 4, LV_PART_MAIN);

  lv_obj_t* otaBadge = lv_obj_create(otaPopup_);
  lv_obj_set_size(otaBadge, 40, 40);
  lv_obj_align(otaBadge, LV_ALIGN_TOP_MID, 0, 20);
  lv_obj_set_style_radius(otaBadge, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(otaBadge, lv_color_hex(0x0284C7), 0);
  lv_obj_set_style_border_width(otaBadge, 0, 0);
  lv_obj_set_style_pad_all(otaBadge, 0, 0);
  lv_obj_clear_flag(otaBadge, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* otaIcon = lv_label_create(otaBadge);
  lv_label_set_text(otaIcon, LV_SYMBOL_DOWNLOAD);
  lv_obj_set_style_text_color(otaIcon, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_text_font(otaIcon, &lv_font_montserrat_20, 0);
  lv_obj_center(otaIcon);

  lv_obj_t* otaTitle = lv_label_create(otaPopup_);
  lv_label_set_text(otaTitle, shapeLaoText("ກຳລັງອັບເດດໂປຣແກຣມຜ່ານ WiFi").c_str());
  lv_obj_set_style_text_color(otaTitle, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_text_font(otaTitle, &notosanslao_shaped_20, 0);
  lv_obj_align(otaTitle, LV_ALIGN_TOP_MID, 0, 72);

  lv_obj_t* otaWarn = lv_label_create(otaPopup_);
  lv_label_set_text(otaWarn, shapeLaoText("ກະລຸນາຢ່າປິດໄຟ (Do not turn off!)").c_str());
  lv_obj_set_style_text_color(otaWarn, lv_color_hex(0xFBBF24), 0);
  lv_obj_set_style_text_font(otaWarn, &notosanslao_shaped_20, 0);
  lv_obj_align(otaWarn, LV_ALIGN_TOP_MID, 0, 102);

  // OTA Progress Bar
  otaBar_ = lv_bar_create(otaPopup_);
  lv_obj_set_size(otaBar_, 320, 16);
  lv_obj_align(otaBar_, LV_ALIGN_TOP_MID, 0, 138);
  lv_bar_set_range(otaBar_, 0, 100);
  lv_bar_set_value(otaBar_, 0, LV_ANIM_ON);
  lv_obj_set_style_bg_color(otaBar_, lv_color_hex(0x1E293B), LV_PART_MAIN);
  lv_obj_set_style_bg_color(otaBar_, lv_color_hex(0x06B6D4), LV_PART_INDICATOR);
  lv_obj_set_style_bg_grad_color(otaBar_, lv_color_hex(0x38BDF8), LV_PART_INDICATOR);
  lv_obj_set_style_bg_grad_dir(otaBar_, LV_GRAD_DIR_HOR, LV_PART_INDICATOR);
  lv_obj_set_style_radius(otaBar_, 8, LV_PART_MAIN);
  lv_obj_set_style_radius(otaBar_, 8, LV_PART_INDICATOR);

  otaPercentLabel_ = lv_label_create(otaPopup_);
  lv_label_set_text(otaPercentLabel_, "0 %");
  lv_obj_set_style_text_color(otaPercentLabel_, lv_color_hex(0x38BDF8), 0);
  lv_obj_set_style_text_font(otaPercentLabel_, &lv_font_montserrat_20, 0);
  lv_obj_align(otaPercentLabel_, LV_ALIGN_TOP_MID, 0, 160);

  otaMsgLabel_ = lv_label_create(otaPopup_);
  lv_label_set_text(otaMsgLabel_, shapeLaoText("ກຳລັງເຊື່ອມຕໍ່ລະບົບ...").c_str());
  lv_obj_set_style_text_color(otaMsgLabel_, lv_color_hex(0x94A3B8), 0);
  lv_obj_set_style_text_font(otaMsgLabel_, &notosanslao_shaped_20, 0);
  lv_obj_align(otaMsgLabel_, LV_ALIGN_TOP_MID, 0, 190);

  lv_obj_add_flag(otaPopup_, LV_OBJ_FLAG_HIDDEN);

  lv_obj_set_parent(settingsButton_.native(), topLayer);
  settingsButton_.size(44, 44);
  settingsButton_.align(Align::BottomRight, -10, -10);
  settingsButton_.color(0x263746);
  settingsButton_.radius(6);
  settingsButton_.onClicked(settingsClicked, this);
  settingsButton_.hidden(true);

  configurePage(select_, 0xB8DCFA); // Rich sky-blue top gradient base
  lv_obj_set_style_bg_grad_color(select_.native(), lv_color_hex(0xE2F1FD), LV_PART_MAIN);
  lv_obj_set_style_bg_grad_dir(select_.native(), LV_GRAD_DIR_VER, LV_PART_MAIN);

  selectTitle_.parent(select_);
  selectTitle_.font(&notosanslao_shaped_20); // Reduced Lao title size to 20px
  selectTitle_.textColor(0x0B2239); // Deep crisp navy
  selectTitle_.align(Align::TopLeft, 108, 4); // Positioned at y=4 so selectPromoPill_ fits cleanly at y=28..56
  lv_obj_set_width(selectTitle_.native(), 314);
  lv_obj_set_style_text_align(selectTitle_.native(), LV_TEXT_ALIGN_CENTER, 0);

  // Divider line (aligned with bottom edge of back button at y=58)
  selectDivider_ = lv_obj_create(select_.native());
  lv_obj_set_size(selectDivider_, 314, 2);
  lv_obj_set_pos(selectDivider_, 108, 58);
  lv_obj_set_style_bg_color(selectDivider_, lv_color_hex(0x5CA2DC), 0);
  lv_obj_set_style_border_width(selectDivider_, 0, 0);
  lv_obj_clear_flag(selectDivider_, LV_OBJ_FLAG_SCROLLABLE);

  // Subtitle (centered below the title; replaced by selectPromoPill_ when promo banner is active)
  selectSubTitle_.parent(select_);
  selectSubTitle_.font(&lv_font_montserrat_14);
  selectSubTitle_.textColor(0x2B4C6B);
  selectSubTitle_.text("Choose payment by temperature");
  lv_obj_set_width(selectSubTitle_.native(), 314);
  lv_obj_set_style_text_align(selectSubTitle_.native(), LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_pos(selectSubTitle_.native(), 108, 34);

  // Header Promo Pill on Page::Select (x=108, y=28, w=314, h=28, border_width=1 -> ST77922 4px-aligned, inner 26px >= lh 23px)
  selectPromoPill_ = lv_obj_create(select_.native());
  lv_obj_set_size(selectPromoPill_, 314, 28);
  lv_obj_set_pos(selectPromoPill_, 108, 28);
  lv_obj_set_style_radius(selectPromoPill_, 8, 0);
  lv_obj_set_style_bg_color(selectPromoPill_, lv_color_hex(0x1D4ED8), 0);
  lv_obj_set_style_bg_opa(selectPromoPill_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(selectPromoPill_, 1, 0);
  lv_obj_set_style_border_color(selectPromoPill_, lv_color_hex(0x93C5FD), 0);
  lv_obj_set_style_shadow_width(selectPromoPill_, 0, 0);
  lv_obj_set_style_pad_all(selectPromoPill_, 0, 0);
  lv_obj_set_style_clip_corner(selectPromoPill_, true, 0);
  lv_obj_clear_flag(selectPromoPill_, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

  selectPromoBadge_ = lv_obj_create(selectPromoPill_);
  lv_obj_set_size(selectPromoBadge_, 64, 20);
  lv_obj_align(selectPromoBadge_, LV_ALIGN_LEFT_MID, 4, 0);
  lv_obj_set_style_radius(selectPromoBadge_, 6, 0);
  lv_obj_set_style_bg_color(selectPromoBadge_, lv_color_hex(0xFACC15), 0);
  lv_obj_set_style_bg_opa(selectPromoBadge_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(selectPromoBadge_, 0, 0);
  lv_obj_set_style_pad_all(selectPromoBadge_, 0, 0);
  lv_obj_clear_flag(selectPromoBadge_, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

  selectPromoBadgeLabel_ = lv_label_create(selectPromoBadge_);
  lv_label_set_text(selectPromoBadgeLabel_, "PROMO");
  lv_obj_set_style_text_font(selectPromoBadgeLabel_, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(selectPromoBadgeLabel_, lv_color_hex(0x0F172A), 0);
  lv_obj_center(selectPromoBadgeLabel_);

  selectPromoText_ = lv_label_create(selectPromoPill_);
  lv_label_set_text(selectPromoText_, "");
  lv_obj_set_width(selectPromoText_, 234);
  lv_label_set_long_mode(selectPromoText_, LV_LABEL_LONG_SCROLL_CIRCULAR);
  lv_obj_set_style_anim_speed(selectPromoText_, 35, 0);
  lv_obj_set_style_text_font(selectPromoText_, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(selectPromoText_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_align(selectPromoText_, LV_ALIGN_LEFT_MID, 72, 0);
  lv_obj_add_flag(selectPromoPill_, LV_OBJ_FLAG_HIDDEN);

  // Redesigned select back button (centered back arrow and BACK text)
  selectBack_.parent(select_);
  selectBack_.size(96, 48);
  selectBack_.align(Align::TopLeft, 8, 8);
  selectBack_.color(0x0A5C9E);
  selectBack_.radius(8);
  selectBack_.text(LV_SYMBOL_LEFT " BACK");
  selectBack_.label().font(&lv_font_montserrat_20);
  selectBack_.onClicked(backClicked, this);

  // Compact Top-Right Countdown Timer Pill on Screen 2 (Page::Select)
  selectTimerPill_ = lv_obj_create(select_.native());
  lv_obj_set_size(selectTimerPill_, 46, 26);
  lv_obj_set_pos(selectTimerPill_, 426, 10);
  lv_obj_set_style_radius(selectTimerPill_, 7, 0);
  lv_obj_set_style_bg_color(selectTimerPill_, lv_color_hex(0x0B2239), 0);
  lv_obj_set_style_bg_opa(selectTimerPill_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(selectTimerPill_, 1, 0);
  lv_obj_set_style_border_color(selectTimerPill_, lv_color_hex(0x38BDF8), 0);
  lv_obj_set_style_pad_all(selectTimerPill_, 0, 0);
  lv_obj_clear_flag(selectTimerPill_, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

  selectTimerLabel_ = lv_label_create(selectTimerPill_);
  lv_label_set_text_fmt(selectTimerLabel_, "%us", static_cast<unsigned>(config::PageTimeoutMs / 1000U));
  lv_obj_set_style_text_font(selectTimerLabel_, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(selectTimerLabel_, lv_color_hex(0xFBBF24), 0);
  lv_obj_center(selectTimerLabel_);

  // Swapped positions: HOT (left), WARM (middle), COLD (right)
  const char* laoNames[3] = {"ນ້ຳເຢັນ", "ນ້ຳອຸ່ນ", "ນ້ຳຮ້ອນ"};
  const char* engNames[3] = {"COLD", "WARM", "HOT"};
  const uint32_t colors[3] = {0x1A8CFF, 0xFEBD3B, 0xFF5522}; // Cold, Warm, Hot colors
  const uint32_t pillColors[3] = {0x0062CC, 0xDF8800, 0xD93400}; // Crisp capsule badge colors
  const uint32_t cardAccentColors[3] = {0x1A8CFF, 0xF09B0A, 0xFF5522}; // Matching vivid accent for price cards

  for (uint8_t opt = 1; opt <= 3; ++opt) {
    uint8_t i = opt - 1; // 0: Cold, 1: Warm, 2: Hot
    uint8_t col = 3 - opt; // 2: Cold (right), 1: Warm (middle), 0: Hot (left)
    int x_pos = 10 + col * 155;

    optionButtons_[i].parent(select_);
    optionButtons_[i].text(laoNames[i]);
    optionButtons_[i].label().font(&notosanslao_shaped_25);
    optionButtons_[i].size(142, 166);
    optionButtons_[i].position(x_pos, 70);
    optionButtons_[i].color(colors[i]);
    optionButtons_[i].radius(12);
    optionButtons_[i].onClicked(optionClicked, reinterpret_cast<void*>(opt));
    lv_obj_set_style_text_align(optionButtons_[i].label().native(), LV_TEXT_ALIGN_CENTER, 0);

    // 3D tactile dimensions: Drop Shadow and semi-transparent white highlight border
    lv_obj_t* nativeBtn = optionButtons_[i].native();
    lv_obj_set_style_pad_all(nativeBtn, 0, 0);
    lv_obj_set_style_shadow_width(nativeBtn, 14, 0);
    lv_obj_set_style_shadow_opa(nativeBtn, LV_OPA_30, 0);
    lv_obj_set_style_shadow_color(nativeBtn, lv_color_hex(0x173E59), 0);
    lv_obj_set_style_shadow_ofs_y(nativeBtn, 5, 0);
    lv_obj_set_style_border_width(nativeBtn, 2, 0);
    lv_obj_set_style_border_color(nativeBtn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(nativeBtn, LV_OPA_40, 0);
    lv_obj_set_style_translate_y(nativeBtn, 2, LV_STATE_PRESSED);

    // Smart Home Water Wave Card: Double layered waves at bottom + clean Lao text & capsule pill at top
    createTempBadgeIcon(nativeBtn, opt);
    lv_obj_t* btnLbl = optionButtons_[i].label().native();
    lv_obj_move_foreground(btnLbl);
    lv_obj_align(btnLbl, LV_ALIGN_TOP_MID, 0, 12);

    // Sleek capsule badge [ HOT ] / [ WARM ] / [ COLD ] below Lao text, above the water waves
    lv_obj_t* engPill = lv_obj_create(nativeBtn);
    lv_obj_set_size(engPill, 94, 28);
    lv_obj_align(engPill, LV_ALIGN_TOP_MID, 0, 46);
    lv_obj_set_style_radius(engPill, 14, 0);
    lv_obj_set_style_bg_color(engPill, lv_color_hex(pillColors[i]), 0);
    lv_obj_set_style_bg_opa(engPill, LV_OPA_80, 0);
    lv_obj_set_style_border_width(engPill, 1, 0);
    lv_obj_set_style_border_color(engPill, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(engPill, LV_OPA_50, 0);
    lv_obj_set_style_pad_all(engPill, 0, 0);
    lv_obj_clear_flag(engPill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(engPill, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* engLbl = lv_label_create(engPill);
    lv_label_set_text(engLbl, engNames[i]);
    lv_obj_set_style_text_font(engLbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(engLbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(engLbl);

    // Promo discount badge on bottom of temperature card (hidden unless slot has promo discount)
    washerPromoBadge_[i] = lv_obj_create(nativeBtn);
    lv_obj_set_size(washerPromoBadge_[i], 78, 22);
    lv_obj_align(washerPromoBadge_[i], LV_ALIGN_BOTTOM_MID, 0, -8);
    lv_obj_set_style_radius(washerPromoBadge_[i], 8, 0);
    lv_obj_set_style_bg_color(washerPromoBadge_[i], lv_color_hex(0xFACC15), 0);
    lv_obj_set_style_bg_opa(washerPromoBadge_[i], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(washerPromoBadge_[i], 1, 0);
    lv_obj_set_style_border_color(washerPromoBadge_[i], lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_shadow_width(washerPromoBadge_[i], 0, 0);
    lv_obj_set_style_pad_all(washerPromoBadge_[i], 0, 0);
    lv_obj_clear_flag(washerPromoBadge_[i], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    washerPromoBadgeLabel_[i] = lv_label_create(washerPromoBadge_[i]);
    lv_label_set_text(washerPromoBadgeLabel_[i], "-20%");
    lv_obj_set_style_text_font(washerPromoBadgeLabel_[i], &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(washerPromoBadgeLabel_[i], lv_color_hex(0x0F172A), 0);
    lv_obj_center(washerPromoBadgeLabel_[i]);
    lv_obj_add_flag(washerPromoBadge_[i], LV_OBJ_FLAG_HIDDEN);

    priceCards_[i] = lv_obj_create(select_.native());
    lv_obj_set_size(priceCards_[i], 142, 56);
    lv_obj_set_pos(priceCards_[i], x_pos, 248);
    lv_obj_set_style_radius(priceCards_[i], 10, 0);
    lv_obj_set_style_bg_color(priceCards_[i], lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(priceCards_[i], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(priceCards_[i], 2, 0);
    lv_obj_set_style_border_color(priceCards_[i], lv_color_hex(cardAccentColors[i]), 0);
    lv_obj_set_style_shadow_width(priceCards_[i], 14, 0);
    lv_obj_set_style_shadow_opa(priceCards_[i], LV_OPA_30, 0);
    lv_obj_set_style_shadow_color(priceCards_[i], lv_color_hex(0x173E59), 0);
    lv_obj_set_style_shadow_ofs_y(priceCards_[i], 4, 0);
    lv_obj_set_style_pad_all(priceCards_[i], 0, 0);
    lv_obj_clear_flag(priceCards_[i], LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(priceCards_[i], LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(priceCards_[i], priceCardClicked, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<uintptr_t>(opt)));

    // Colored bottom ribbon inside price card matching the temperature button (switches to promo style on discount)
    lv_obj_t* priceRibbon = lv_obj_create(priceCards_[i]);
    priceRibbons_[i] = priceRibbon;
    lv_obj_set_size(priceRibbon, 138, 19);
    lv_obj_align(priceRibbon, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_radius(priceRibbon, 6, 0);
    lv_obj_set_style_bg_color(priceRibbon, lv_color_hex(cardAccentColors[i]), 0);
    lv_obj_set_style_bg_opa(priceRibbon, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(priceRibbon, 0, 0);
    lv_obj_set_style_pad_all(priceRibbon, 0, 0);
    lv_obj_clear_flag(priceRibbon, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(priceRibbon, LV_OBJ_FLAG_CLICKABLE);

    // Strikethrough original price on left of ribbon when slot promo is active
    priceOrigLabels_[i] = lv_label_create(priceRibbon);
    lv_label_set_text(priceOrigLabels_[i], "");
    lv_obj_set_style_text_font(priceOrigLabels_[i], &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(priceOrigLabels_[i], lv_color_hex(0xDBEAFE), 0);
    lv_obj_set_style_text_decor(priceOrigLabels_[i], LV_TEXT_DECOR_STRIKETHROUGH, 0);
    lv_obj_align(priceOrigLabels_[i], LV_ALIGN_LEFT_MID, 6, 0);
    lv_obj_add_flag(priceOrigLabels_[i], LV_OBJ_FLAG_HIDDEN);

    // Sub-label inside colored ribbon ("PRICE" normally, or "-X%" discount text on right when promo active)
    lv_obj_t* priceTitle = lv_label_create(priceRibbon);
    priceRibbonLabels_[i] = priceTitle;
    lv_label_set_text(priceTitle, "PRICE");
    lv_obj_set_style_text_font(priceTitle, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(priceTitle, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(priceTitle);

    priceLabels_[i].parent(select_);
    lv_obj_set_parent(priceLabels_[i].native(), priceCards_[i]);
    priceLabels_[i].font(&lv_font_montserrat_20);
    priceLabels_[i].text("-- LAK");
    priceLabels_[i].textColor(0x0B2239);
    priceLabels_[i].align(Align::TopCenter, 0, 6);
  }

  configurePage(qr_, 0xB8DCFA); // Rich sky-blue top gradient base matching theme
  lv_obj_set_style_bg_grad_color(qr_.native(), lv_color_hex(0xE2F1FD), LV_PART_MAIN);
  lv_obj_set_style_bg_grad_dir(qr_.native(), LV_GRAD_DIR_VER, LV_PART_MAIN);

  qrTitle_.parent(qr_);
  qrTitle_.text("ສະແກນຈ່າຍເງິນດ້ວຍແອບທະນາຄານ");
  qrTitle_.font(&notosanslao_shaped_20); // Reduced Lao title size to 20px
  qrTitle_.textColor(0x0B2239); // Deep crisp navy
  qrTitle_.align(Align::TopLeft, 120, 8); // Positioned at y=8 to align with back button
  lv_obj_set_width(qrTitle_.native(), 350);
  lv_obj_set_style_text_align(qrTitle_.native(), LV_TEXT_ALIGN_CENTER, 0);

  // Divider line (aligned with bottom edge of back button at y=58)
  qrDivider_ = lv_obj_create(qr_.native());
  lv_obj_set_size(qrDivider_, 350, 2);
  lv_obj_set_pos(qrDivider_, 120, 58);
  lv_obj_set_style_bg_color(qrDivider_, lv_color_hex(0x5CA2DC), 0);
  lv_obj_set_style_border_width(qrDivider_, 0, 0);
  lv_obj_clear_flag(qrDivider_, LV_OBJ_FLAG_SCROLLABLE);

  // Subtitle (centered below the title)
  qrSubTitle_.parent(qr_);
  qrSubTitle_.text("Scan to pay with Mobile Banking");
  qrSubTitle_.font(&lv_font_montserrat_14); // Reduced to Montserrat 14 for better fit
  qrSubTitle_.textColor(0x2B4C6B);
  lv_obj_set_width(qrSubTitle_.native(), 350);
  lv_obj_set_style_text_align(qrSubTitle_.native(), LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_pos(qrSubTitle_.native(), 120, 36);

  // Redesigned QR back button (centered back arrow and BACK text)
  qrBack_.parent(qr_);
  qrBack_.size(106, 50);
  qrBack_.align(Align::TopLeft, 10, 8);
  qrBack_.color(0x0A5C9E);
  qrBack_.radius(8);
  qrBack_.text(LV_SYMBOL_LEFT " BACK");
  qrBack_.label().font(&lv_font_montserrat_20);
  qrBack_.onClicked(backClicked, this);

  // Centered QR Card (210x210, centered vertically between y=60 divider and y=280 bottom bar -> y=65)
  qrCard_ = lv_obj_create(qr_.native());
  lv_obj_set_size(qrCard_, 210, 210);
  lv_obj_set_pos(qrCard_, 135, 65);
  lv_obj_set_style_radius(qrCard_, 14, 0);
  lv_obj_set_style_bg_color(qrCard_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_bg_opa(qrCard_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(qrCard_, 2, 0);
  lv_obj_set_style_border_color(qrCard_, lv_color_hex(0x1A8CFF), 0);
  lv_obj_set_style_shadow_width(qrCard_, 18, 0);
  lv_obj_set_style_shadow_opa(qrCard_, LV_OPA_30, 0);
  lv_obj_set_style_shadow_color(qrCard_, lv_color_hex(0x173E59), 0);
  lv_obj_set_style_shadow_ofs_y(qrCard_, 5, 0);
  lv_obj_set_style_pad_all(qrCard_, 0, 0);
  lv_obj_clear_flag(qrCard_, LV_OBJ_FLAG_SCROLLABLE);

  // QR Code (190x190) centered equally on all 4 sides inside the 210x210 card
  qrCode_ = lv_qrcode_create(qrCard_, 190, lv_color_hex(0x111111), lv_color_hex(0xFFFFFF));
  lv_obj_center(qrCode_);
  const char* waiting = "WAITING_FOR_PAYMENT";
  lv_qrcode_update(qrCode_, waiting, strlen(waiting));

  // Keep LaoQR logo centered inside the QR Code
  laoQr_.parent(qr_);
  lv_obj_set_parent(laoQr_.native(), qrCard_);
  lv_obj_center(laoQr_.native());
  lv_obj_add_flag(qrCard_, LV_OBJ_FLAG_HIDDEN); // Hidden by default (until loaded)

  // Centered Loading Box (210x210, centered vertically between y=60 divider and y=280 bottom bar -> y=65)
  qrLoadingBox_ = lv_obj_create(qr_.native());
  lv_obj_set_size(qrLoadingBox_, 210, 210);
  lv_obj_set_pos(qrLoadingBox_, 135, 65);
  lv_obj_set_style_radius(qrLoadingBox_, 14, 0);
  lv_obj_set_style_bg_color(qrLoadingBox_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_bg_opa(qrLoadingBox_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(qrLoadingBox_, 2, 0);
  lv_obj_set_style_border_color(qrLoadingBox_, lv_color_hex(0x1A8CFF), 0);
  lv_obj_set_style_shadow_width(qrLoadingBox_, 18, 0);
  lv_obj_set_style_shadow_opa(qrLoadingBox_, LV_OPA_30, 0);
  lv_obj_set_style_shadow_color(qrLoadingBox_, lv_color_hex(0x173E59), 0);
  lv_obj_set_style_shadow_ofs_y(qrLoadingBox_, 5, 0);
  lv_obj_set_style_pad_all(qrLoadingBox_, 0, 0);
  lv_obj_set_style_clip_corner(qrLoadingBox_, true, 0);
  lv_obj_clear_flag(qrLoadingBox_, LV_OBJ_FLAG_SCROLLABLE);

  // Pulsing outer halo behind the dual spinner rings
  qrLoadingHalo_ = lv_obj_create(qrLoadingBox_);
  lv_obj_set_size(qrLoadingHalo_, 126, 126);
  lv_obj_align(qrLoadingHalo_, LV_ALIGN_CENTER, 0, -16);
  lv_obj_set_style_radius(qrLoadingHalo_, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(qrLoadingHalo_, lv_color_hex(0xE0F2FE), 0);
  lv_obj_set_style_bg_opa(qrLoadingHalo_, LV_OPA_80, 0);
  lv_obj_set_style_border_width(qrLoadingHalo_, 0, 0);
  lv_obj_clear_flag(qrLoadingHalo_, LV_OBJ_FLAG_SCROLLABLE);

  // Outer sweeping spinner ring
  qrLoadingArc_ = lv_arc_create(qrLoadingBox_);
  lv_obj_set_size(qrLoadingArc_, 116, 116);
  lv_obj_align(qrLoadingArc_, LV_ALIGN_CENTER, 0, -16);
  lv_arc_set_bg_angles(qrLoadingArc_, 0, 360);
  lv_arc_set_angles(qrLoadingArc_, 0, 210);
  lv_obj_set_style_arc_width(qrLoadingArc_, 8, LV_PART_MAIN);
  lv_obj_set_style_arc_color(qrLoadingArc_, lv_color_hex(0xE2E8F0), LV_PART_MAIN);
  lv_obj_set_style_arc_width(qrLoadingArc_, 8, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(qrLoadingArc_, lv_color_hex(0x1A8CFF), LV_PART_INDICATOR);
  lv_obj_set_style_arc_rounded(qrLoadingArc_, true, LV_PART_INDICATOR);
  lv_obj_remove_style(qrLoadingArc_, nullptr, LV_PART_KNOB);
  lv_obj_clear_flag(qrLoadingArc_, LV_OBJ_FLAG_CLICKABLE);

  // Inner counter-rotating ring
  qrLoadingInnerArc_ = lv_arc_create(qrLoadingBox_);
  lv_obj_set_size(qrLoadingInnerArc_, 90, 90);
  lv_obj_align(qrLoadingInnerArc_, LV_ALIGN_CENTER, 0, -16);
  lv_arc_set_bg_angles(qrLoadingInnerArc_, 0, 360);
  lv_arc_set_angles(qrLoadingInnerArc_, 0, 120);
  lv_obj_set_style_arc_width(qrLoadingInnerArc_, 5, LV_PART_MAIN);
  lv_obj_set_style_arc_color(qrLoadingInnerArc_, lv_color_hex(0xF1F5F9), LV_PART_MAIN);
  lv_obj_set_style_arc_width(qrLoadingInnerArc_, 5, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(qrLoadingInnerArc_, lv_color_hex(0x38BDF8), LV_PART_INDICATOR);
  lv_obj_set_style_arc_rounded(qrLoadingInnerArc_, true, LV_PART_INDICATOR);
  lv_obj_remove_style(qrLoadingInnerArc_, nullptr, LV_PART_KNOB);
  lv_obj_clear_flag(qrLoadingInnerArc_, LV_OBJ_FLAG_CLICKABLE);

  // Center Mini QR Scanner Viewfinder (60x60 rounded box with 2x2 QR finder blocks + sweeping laser)
  qrScannerBox_ = lv_obj_create(qrLoadingBox_);
  lv_obj_set_size(qrScannerBox_, 60, 60);
  lv_obj_align(qrScannerBox_, LV_ALIGN_CENTER, 0, -16);
  lv_obj_set_style_radius(qrScannerBox_, 12, 0);
  lv_obj_set_style_bg_color(qrScannerBox_, lv_color_hex(0x0F172A), 0);
  lv_obj_set_style_bg_opa(qrScannerBox_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(qrScannerBox_, 2, 0);
  lv_obj_set_style_border_color(qrScannerBox_, lv_color_hex(0x1A8CFF), 0);
  lv_obj_set_style_pad_all(qrScannerBox_, 0, 0);
  lv_obj_clear_flag(qrScannerBox_, LV_OBJ_FLAG_SCROLLABLE);

  const int qx[4] = {9, 31, 9, 31};
  const int qy[4] = {9, 9, 31, 31};
  for (uint8_t b = 0; b < 4; ++b) {
    qrFinderBlocks_[b] = lv_obj_create(qrScannerBox_);
    lv_obj_set_size(qrFinderBlocks_[b], 16, 16);
    lv_obj_set_pos(qrFinderBlocks_[b], qx[b], qy[b]);
    lv_obj_set_style_radius(qrFinderBlocks_[b], 4, 0);
    lv_obj_set_style_pad_all(qrFinderBlocks_[b], 0, 0);
    lv_obj_clear_flag(qrFinderBlocks_[b], LV_OBJ_FLAG_SCROLLABLE);
    if (b < 3) {
      // 3 QR corner finder squares (hollow white frame)
      lv_obj_set_style_bg_color(qrFinderBlocks_[b], lv_color_hex(0x0F172A), 0);
      lv_obj_set_style_border_width(qrFinderBlocks_[b], 3, 0);
      lv_obj_set_style_border_color(qrFinderBlocks_[b], lv_color_hex(0xFFFFFF), 0);
    } else {
      // Bottom-right themed data module
      lv_obj_set_style_bg_color(qrFinderBlocks_[b], lv_color_hex(0x1A8CFF), 0);
      lv_obj_set_style_border_width(qrFinderBlocks_[b], 0, 0);
    }
  }

  // Sweeping horizontal laser scan bar across the mini QR viewfinder
  qrScanLaser_ = lv_obj_create(qrScannerBox_);
  lv_obj_set_size(qrScanLaser_, 48, 4);
  lv_obj_set_pos(qrScanLaser_, 4, 8);
  lv_obj_set_style_radius(qrScanLaser_, 2, 0);
  lv_obj_set_style_bg_color(qrScanLaser_, lv_color_hex(0x38BDF8), 0);
  lv_obj_set_style_border_width(qrScanLaser_, 0, 0);
  lv_obj_set_style_shadow_width(qrScanLaser_, 10, 0);
  lv_obj_set_style_shadow_color(qrScanLaser_, lv_color_hex(0x38BDF8), 0);
  lv_obj_set_style_shadow_opa(qrScanLaser_, LV_OPA_90, 0);
  lv_obj_clear_flag(qrScanLaser_, LV_OBJ_FLAG_SCROLLABLE);

  // 4 rising water/theme bubbles on the left & right sides of the loading card
  for (uint8_t b = 0; b < 4; ++b) {
    qrLoadingBubbles_[b] = lv_obj_create(qrLoadingBox_);
    const int bSz = (b % 2 == 0) ? 10 : 7;
    lv_obj_set_size(qrLoadingBubbles_[b], bSz, bSz);
    lv_obj_set_style_radius(qrLoadingBubbles_[b], LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(qrLoadingBubbles_[b], lv_color_hex(0x1A8CFF), 0);
    lv_obj_set_style_bg_opa(qrLoadingBubbles_[b], LV_OPA_60, 0);
    lv_obj_set_style_border_width(qrLoadingBubbles_[b], 1, 0);
    lv_obj_set_style_border_color(qrLoadingBubbles_[b], lv_color_hex(0xFFFFFF), 0);
    lv_obj_clear_flag(qrLoadingBubbles_[b], LV_OBJ_FLAG_SCROLLABLE);
  }

  // Loading label ("ກຳລັງໂຫຼດ...")
  qrLoadingLabel_.parent(qr_);
  lv_obj_set_parent(qrLoadingLabel_.native(), qrLoadingBox_);
  qrLoadingLabel_.font(&notosanslao_shaped_20);
  qrLoadingLabel_.textColor(0x0B2239);
  qrLoadingLabel_.text("ກຳລັງໂຫຼດ");
  qrLoadingLabel_.align(Align::BottomCenter, 0, -10);
  lv_obj_set_style_text_align(qrLoadingLabel_.native(), LV_TEXT_ALIGN_CENTER, 0);

  // Left-side QR Page LAPNet All-Bank Card (centered in the left space x=12..124, matching qrTimeoutCard_)
  qrLapnetCard_ = lv_obj_create(qr_.native());
  lv_obj_set_size(qrLapnetCard_, 112, 134);
  lv_obj_set_pos(qrLapnetCard_, 12, 103);
  lv_obj_set_style_radius(qrLapnetCard_, 14, 0);
  lv_obj_set_style_bg_color(qrLapnetCard_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_bg_opa(qrLapnetCard_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(qrLapnetCard_, 2, 0);
  lv_obj_set_style_border_color(qrLapnetCard_, lv_color_hex(0x1A8CFF), 0);
  lv_obj_set_style_shadow_width(qrLapnetCard_, 14, 0);
  lv_obj_set_style_shadow_opa(qrLapnetCard_, LV_OPA_20, 0);
  lv_obj_set_style_shadow_color(qrLapnetCard_, lv_color_hex(0x173E59), 0);
  lv_obj_set_style_shadow_ofs_y(qrLapnetCard_, 4, 0);
  lv_obj_set_style_pad_all(qrLapnetCard_, 0, 0);
  lv_obj_clear_flag(qrLapnetCard_, LV_OBJ_FLAG_SCROLLABLE);

  qrLapnetImg_ = lv_img_create(qrLapnetCard_);
  lv_img_set_src(qrLapnetImg_, &img_lapnet);
  lv_obj_center(qrLapnetImg_);
  lv_obj_clear_flag(qrLapnetImg_, LV_OBJ_FLAG_CLICKABLE);

  qrLapnetTitle_ = lv_label_create(qrLapnetCard_);
  lv_label_set_text(qrLapnetTitle_, "BCEL OnePay");
  lv_obj_set_style_text_font(qrLapnetTitle_, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(qrLapnetTitle_, lv_color_hex(0x0B2239), 0);
  lv_obj_align(qrLapnetTitle_, LV_ALIGN_BOTTOM_MID, 0, -10);
  lv_obj_add_flag(qrLapnetTitle_, LV_OBJ_FLAG_HIDDEN);

  // Right-side QR Page Countdown Timer Card (centered in the right space x=356..468)
  qrTimeoutCard_ = lv_obj_create(qr_.native());
  lv_obj_set_size(qrTimeoutCard_, 112, 134);
  lv_obj_set_pos(qrTimeoutCard_, 356, 103);
  lv_obj_set_style_radius(qrTimeoutCard_, 14, 0);
  lv_obj_set_style_bg_color(qrTimeoutCard_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_bg_opa(qrTimeoutCard_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(qrTimeoutCard_, 2, 0);
  lv_obj_set_style_border_color(qrTimeoutCard_, lv_color_hex(0x1A8CFF), 0);
  lv_obj_set_style_shadow_width(qrTimeoutCard_, 14, 0);
  lv_obj_set_style_shadow_opa(qrTimeoutCard_, LV_OPA_20, 0);
  lv_obj_set_style_shadow_color(qrTimeoutCard_, lv_color_hex(0x173E59), 0);
  lv_obj_set_style_shadow_ofs_y(qrTimeoutCard_, 4, 0);
  lv_obj_set_style_pad_all(qrTimeoutCard_, 0, 0);
  lv_obj_clear_flag(qrTimeoutCard_, LV_OBJ_FLAG_SCROLLABLE);

  qrTimeoutArc_ = lv_arc_create(qrTimeoutCard_);
  lv_obj_set_size(qrTimeoutArc_, 76, 76);
  lv_obj_align(qrTimeoutArc_, LV_ALIGN_TOP_MID, 0, 12);
  lv_arc_set_rotation(qrTimeoutArc_, 270);
  lv_arc_set_bg_angles(qrTimeoutArc_, 0, 360);
  lv_arc_set_range(qrTimeoutArc_, 0, config::QrScanTimeoutMs / 1000U);
  lv_arc_set_value(qrTimeoutArc_, config::QrScanTimeoutMs / 1000U);
  lv_obj_set_style_arc_width(qrTimeoutArc_, 6, LV_PART_MAIN);
  lv_obj_set_style_arc_color(qrTimeoutArc_, lv_color_hex(0xE2E8F0), LV_PART_MAIN);
  lv_obj_set_style_arc_width(qrTimeoutArc_, 6, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(qrTimeoutArc_, lv_color_hex(0x1A8CFF), LV_PART_INDICATOR);
  lv_obj_set_style_arc_rounded(qrTimeoutArc_, true, LV_PART_INDICATOR);
  lv_obj_remove_style(qrTimeoutArc_, nullptr, LV_PART_KNOB);
  lv_obj_clear_flag(qrTimeoutArc_, LV_OBJ_FLAG_CLICKABLE);

  qrTimeoutValLabel_ = lv_label_create(qrTimeoutArc_);
  lv_label_set_text_fmt(qrTimeoutValLabel_, "%us", static_cast<unsigned>(config::QrScanTimeoutMs / 1000U));
  lv_obj_set_style_text_font(qrTimeoutValLabel_, &lv_font_montserrat_20, 0);
  lv_obj_set_style_text_color(qrTimeoutValLabel_, lv_color_hex(0x0B2239), 0);
  lv_obj_center(qrTimeoutValLabel_);

  lv_obj_t* qrTimeTitle = lv_label_create(qrTimeoutCard_);
  lv_label_set_text(qrTimeTitle, shapeLaoText("ເວລາສະແກນ").c_str());
  lv_obj_set_style_text_font(qrTimeTitle, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(qrTimeTitle, lv_color_hex(0x2B4C6B), 0);
  lv_obj_align(qrTimeTitle, LV_ALIGN_BOTTOM_MID, 0, -6);
  lv_obj_add_flag(qrTimeoutCard_, LV_OBJ_FLAG_HIDDEN);

  // Compact Promo Badge above left bank card (112x32 at x=12, y=64 -> 4px-aligned, zero QR shrink)
  qrPromoBadge_ = lv_obj_create(qr_.native());
  lv_obj_set_size(qrPromoBadge_, 112, 32);
  lv_obj_set_pos(qrPromoBadge_, 12, 64);
  lv_obj_set_style_radius(qrPromoBadge_, 8, 0);
  lv_obj_set_style_bg_color(qrPromoBadge_, lv_color_hex(0x1E3A8A), 0);
  lv_obj_set_style_bg_opa(qrPromoBadge_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(qrPromoBadge_, 2, 0);
  lv_obj_set_style_border_color(qrPromoBadge_, lv_color_hex(0xFACC15), 0);
  lv_obj_set_style_shadow_width(qrPromoBadge_, 0, 0);
  lv_obj_set_style_pad_all(qrPromoBadge_, 0, 0);
  lv_obj_clear_flag(qrPromoBadge_, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

  qrPromoBadgeLabel_ = lv_label_create(qrPromoBadge_);
  lv_label_set_text(qrPromoBadgeLabel_, "PROMO");
  lv_obj_set_style_text_font(qrPromoBadgeLabel_, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(qrPromoBadgeLabel_, lv_color_hex(0xFDE047), 0);
  lv_obj_center(qrPromoBadgeLabel_);
  lv_obj_add_flag(qrPromoBadge_, LV_OBJ_FLAG_HIDDEN);

  // Compact Original Strikethrough Price pill below left bank card (112x28 at x=12, y=244 -> 4px-aligned)
  qrPromoSavePill_ = lv_obj_create(qr_.native());
  lv_obj_set_size(qrPromoSavePill_, 112, 28);
  lv_obj_set_pos(qrPromoSavePill_, 12, 244);
  lv_obj_set_style_radius(qrPromoSavePill_, 8, 0);
  lv_obj_set_style_bg_color(qrPromoSavePill_, lv_color_hex(0x1D4ED8), 0);
  lv_obj_set_style_bg_opa(qrPromoSavePill_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(qrPromoSavePill_, 1, 0);
  lv_obj_set_style_border_color(qrPromoSavePill_, lv_color_hex(0x93C5FD), 0);
  lv_obj_set_style_shadow_width(qrPromoSavePill_, 0, 0);
  lv_obj_set_style_pad_all(qrPromoSavePill_, 0, 0);
  lv_obj_clear_flag(qrPromoSavePill_, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

  qrPromoSaveLabel_ = lv_label_create(qrPromoSavePill_);
  lv_label_set_text(qrPromoSaveLabel_, "");
  lv_obj_set_style_text_font(qrPromoSaveLabel_, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(qrPromoSaveLabel_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_text_decor(qrPromoSaveLabel_, LV_TEXT_DECOR_STRIKETHROUGH, 0);
  lv_obj_center(qrPromoSaveLabel_);
  lv_obj_add_flag(qrPromoSavePill_, LV_OBJ_FLAG_HIDDEN);

  // Bottom info bar (x=0, y=280, width=480, height=40, touching bottom edge)
  qrBottomBar_ = lv_obj_create(qr_.native());
  lv_obj_set_size(qrBottomBar_, 480, 40);
  lv_obj_set_pos(qrBottomBar_, 0, 280);
  lv_obj_set_style_radius(qrBottomBar_, 0, 0);
  lv_obj_set_style_bg_opa(qrBottomBar_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(qrBottomBar_, 0, 0);
  lv_obj_set_style_pad_all(qrBottomBar_, 0, 0);
  lv_obj_clear_flag(qrBottomBar_, LV_OBJ_FLAG_SCROLLABLE);

  qrInfoLabel_.parent(qr_);
  lv_obj_set_parent(qrInfoLabel_.native(), qrBottomBar_);
  qrInfoLabel_.font(&notosanslao_shaped_20);
  qrInfoLabel_.textColor(0xFFFFFF); // White text inside colored bottom bar
  qrInfoLabel_.align(Align::Center, 0, 0);
  lv_obj_set_style_text_align(qrInfoLabel_.native(), LV_TEXT_ALIGN_CENTER, 0);

  configurePage(payment_, 0xB8DCFA); // Rich sky-blue top gradient base
  lv_obj_set_style_bg_grad_color(payment_.native(), lv_color_hex(0xE2F1FD), LV_PART_MAIN);
  lv_obj_set_style_bg_grad_dir(payment_.native(), LV_GRAD_DIR_VER, LV_PART_MAIN);
  
  // Centered modal card for Payment (356x252 with golden top accent)
  paymentCard_ = lv_obj_create(payment_.native());
  lv_obj_set_size(paymentCard_, 356, 252);
  lv_obj_align(paymentCard_, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_radius(paymentCard_, 16, 0);
  lv_obj_set_style_bg_color(paymentCard_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_bg_opa(paymentCard_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(paymentCard_, 2, 0);
  lv_obj_set_style_border_color(paymentCard_, lv_color_hex(0xF59E0B), 0);
  lv_obj_set_style_shadow_width(paymentCard_, 22, 0);
  lv_obj_set_style_shadow_opa(paymentCard_, LV_OPA_30, 0);
  lv_obj_set_style_shadow_color(paymentCard_, lv_color_hex(0x173E59), 0);
  lv_obj_set_style_shadow_ofs_y(paymentCard_, 6, 0);
  lv_obj_set_style_pad_all(paymentCard_, 0, 0);
  lv_obj_clear_flag(paymentCard_, LV_OBJ_FLAG_SCROLLABLE);

  // Pulsing golden halo behind the washer machine
  paymentHalo_ = lv_obj_create(paymentCard_);
  lv_obj_set_size(paymentHalo_, 112, 112);
  lv_obj_align(paymentHalo_, LV_ALIGN_TOP_MID, 0, 26);
  lv_obj_set_style_radius(paymentHalo_, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(paymentHalo_, lv_color_hex(0xFEF3C7), 0);
  lv_obj_set_style_bg_opa(paymentHalo_, LV_OPA_70, 0);
  lv_obj_set_style_border_width(paymentHalo_, 2, 0);
  lv_obj_set_style_border_color(paymentHalo_, lv_color_hex(0xFDE68A), 0);
  lv_obj_clear_flag(paymentHalo_, LV_OBJ_FLAG_SCROLLABLE);

  // Positioned machine centered at y=16
  paymentMachine_ = createWasherMachine(paymentCard_, 0, 16, 140, 122, 0xF8FBFD, &paymentDrum_);
  lv_obj_align(paymentMachine_, LV_ALIGN_TOP_MID, 0, 16);
  lv_obj_set_size(paymentDrum_, 68, 68);
  lv_obj_align(paymentDrum_, LV_ALIGN_BOTTOM_MID, 0, -14);
  lv_obj_set_style_arc_width(paymentDrum_, 10, LV_PART_MAIN);
  lv_obj_set_style_arc_width(paymentDrum_, 10, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(paymentDrum_, lv_color_hex(0xF59E0B), LV_PART_INDICATOR);
  
  // Style the inside of the drum to look like a rich gold coin badge
  lv_obj_set_style_bg_opa(paymentDrum_, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_color(paymentDrum_, lv_color_hex(0xFFE59E), 0);
  lv_obj_set_style_radius(paymentDrum_, LV_RADIUS_CIRCLE, 0);

  lv_obj_t* dollarLabel = lv_label_create(paymentDrum_);
  lv_label_set_text(dollarLabel, "$");
  lv_obj_set_style_text_font(dollarLabel, &lv_font_montserrat_28, 0);
  lv_obj_set_style_text_color(dollarLabel, lv_color_hex(0x996B00), 0);
  lv_obj_center(dollarLabel);
  
  // 3 Animated Flying Gold Coins that stream into the washer drum
  for (uint8_t i = 0; i < 3; ++i) {
    creditDots_[i] = createDot(paymentCard_, 24, 0xFFD34E);
    lv_obj_set_style_border_color(creditDots_[i], lv_color_hex(0xF59E0B), 0);
    lv_obj_set_style_border_width(creditDots_[i], 2, 0);
    lv_obj_t* coinSym = lv_label_create(creditDots_[i]);
    lv_label_set_text(coinSym, "$");
    lv_obj_set_style_text_font(coinSym, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(coinSym, lv_color_hex(0x996B00), 0);
    lv_obj_center(coinSym);
  }

  paymentText_.parent(payment_);
  lv_obj_set_parent(paymentText_.native(), paymentCard_);
  paymentText_.font(&notosanslao_shaped_20);
  paymentText_.textColor(0x0B2239);
  paymentText_.size(336, 52);
  paymentText_.align(Align::BottomCenter, 0, -28);
  lv_obj_set_style_text_align(paymentText_.native(), LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_line_space(paymentText_.native(), 2, 0);

  lv_obj_t* paySub = lv_label_create(paymentCard_);
  lv_label_set_text(paySub, "TRANSFERRING CREDIT...");
  lv_obj_set_style_text_font(paySub, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(paySub, lv_color_hex(0xD97706), 0);
  lv_obj_align(paySub, LV_ALIGN_BOTTOM_MID, 0, -8);

  configurePage(paymentSuccess_, 0xB8DCFA);
  lv_obj_set_style_bg_grad_color(paymentSuccess_.native(), lv_color_hex(0xE2F1FD), LV_PART_MAIN);
  lv_obj_set_style_bg_grad_dir(paymentSuccess_.native(), LV_GRAD_DIR_VER, LV_PART_MAIN);

  // Centered modal card for PaymentSuccess (356x252 with emerald accent)
  paymentSuccessCard_ = lv_obj_create(paymentSuccess_.native());
  lv_obj_set_size(paymentSuccessCard_, 356, 252);
  lv_obj_align(paymentSuccessCard_, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_radius(paymentSuccessCard_, 16, 0);
  lv_obj_set_style_bg_color(paymentSuccessCard_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_bg_opa(paymentSuccessCard_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(paymentSuccessCard_, 2, 0);
  lv_obj_set_style_border_color(paymentSuccessCard_, lv_color_hex(0x12B76A), 0);
  lv_obj_set_style_shadow_width(paymentSuccessCard_, 22, 0);
  lv_obj_set_style_shadow_opa(paymentSuccessCard_, LV_OPA_30, 0);
  lv_obj_set_style_shadow_color(paymentSuccessCard_, lv_color_hex(0x173E59), 0);
  lv_obj_set_style_shadow_ofs_y(paymentSuccessCard_, 6, 0);
  lv_obj_set_style_pad_all(paymentSuccessCard_, 0, 0);
  lv_obj_clear_flag(paymentSuccessCard_, LV_OBJ_FLAG_SCROLLABLE);

  // Layer 1: Expanding Ripple Halo behind the emerald checkmark badge
  paymentSuccessHalo_ = lv_obj_create(paymentSuccessCard_);
  lv_obj_set_size(paymentSuccessHalo_, 136, 136);
  lv_obj_set_pos(paymentSuccessHalo_, 178 - 68, 88 - 68);
  lv_obj_set_style_radius(paymentSuccessHalo_, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(paymentSuccessHalo_, lv_color_hex(0xD1FAE5), 0);
  lv_obj_set_style_bg_opa(paymentSuccessHalo_, LV_OPA_50, 0);
  lv_obj_set_style_border_width(paymentSuccessHalo_, 3, 0);
  lv_obj_set_style_border_color(paymentSuccessHalo_, lv_color_hex(0x34D399), 0);
  lv_obj_set_style_border_opa(paymentSuccessHalo_, LV_OPA_70, 0);
  lv_obj_clear_flag(paymentSuccessHalo_, LV_OBJ_FLAG_SCROLLABLE);

  // Layer 2: Sweeping Outer Emerald Ring (lv_arc 0..360)
  paymentSuccessArc_ = lv_arc_create(paymentSuccessCard_);
  lv_obj_set_size(paymentSuccessArc_, 122, 122);
  lv_obj_set_pos(paymentSuccessArc_, 178 - 61, 88 - 61);
  lv_arc_set_rotation(paymentSuccessArc_, 270);
  lv_arc_set_bg_angles(paymentSuccessArc_, 0, 360);
  lv_arc_set_range(paymentSuccessArc_, 0, 360);
  lv_arc_set_value(paymentSuccessArc_, 360);
  lv_obj_set_style_arc_width(paymentSuccessArc_, 6, LV_PART_MAIN);
  lv_obj_set_style_arc_color(paymentSuccessArc_, lv_color_hex(0xE6F9F0), LV_PART_MAIN);
  lv_obj_set_style_arc_width(paymentSuccessArc_, 6, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(paymentSuccessArc_, lv_color_hex(0x059669), LV_PART_INDICATOR);
  lv_obj_remove_style(paymentSuccessArc_, nullptr, LV_PART_KNOB);
  lv_obj_clear_flag(paymentSuccessArc_, LV_OBJ_FLAG_CLICKABLE);

  // Layer 3: Central Bouncing Emerald Badge
  paymentSuccessCircle_ = lv_obj_create(paymentSuccessCard_);
  lv_obj_set_size(paymentSuccessCircle_, 98, 98);
  lv_obj_set_pos(paymentSuccessCircle_, 178 - 49, 88 - 49);
  lv_obj_set_style_radius(paymentSuccessCircle_, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_opa(paymentSuccessCircle_, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_color(paymentSuccessCircle_, lv_color_hex(0x12B76A), 0);
  lv_obj_set_style_bg_grad_color(paymentSuccessCircle_, lv_color_hex(0x059669), 0);
  lv_obj_set_style_bg_grad_dir(paymentSuccessCircle_, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_border_width(paymentSuccessCircle_, 3, 0);
  lv_obj_set_style_border_color(paymentSuccessCircle_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_shadow_width(paymentSuccessCircle_, 14, 0);
  lv_obj_set_style_shadow_color(paymentSuccessCircle_, lv_color_hex(0x12B76A), 0);
  lv_obj_set_style_shadow_opa(paymentSuccessCircle_, LV_OPA_40, 0);
  lv_obj_set_style_pad_all(paymentSuccessCircle_, 0, 0);
  lv_obj_clear_flag(paymentSuccessCircle_, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_clear_flag(paymentSuccessCircle_, LV_OBJ_FLAG_CLICKABLE);

  // Layer 4: Large Crisp Checkmark (Montserrat 48)
  paymentSuccessCheck_ = lv_label_create(paymentSuccessCircle_);
  lv_label_set_text(paymentSuccessCheck_, LV_SYMBOL_OK);
  lv_obj_set_style_text_font(paymentSuccessCheck_, &lv_font_montserrat_48, 0);
  lv_obj_set_style_text_color(paymentSuccessCheck_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_align(paymentSuccessCheck_, LV_ALIGN_CENTER, 0, 0);

  // Layer 5: 8 Confetti / Sparkle Burst Particles around the circle
  const uint32_t sparkColors[8] = {
    0xFFD34E, 0x12B76A, 0x38BDF8, 0xFF7A45,
    0xFBBF24, 0x10B981, 0x60A5FA, 0xF43F5E
  };
  for (uint8_t i = 0; i < 8; ++i) {
    paymentSuccessSparks_[i] = createDot(paymentSuccessCard_, (i % 2 == 0) ? 12 : 9, sparkColors[i]);
    lv_obj_set_style_border_width(paymentSuccessSparks_[i], 1, 0);
  }

  paymentSuccessText_.parent(paymentSuccess_);
  lv_obj_set_parent(paymentSuccessText_.native(), paymentSuccessCard_);
  paymentSuccessText_.font(&notosanslao_shaped_20);
  paymentSuccessText_.textColor(0x0B2239);
  paymentSuccessText_.size(336, 34);
  paymentSuccessText_.align(Align::BottomCenter, 0, -30);
  lv_obj_set_style_text_align(paymentSuccessText_.native(), LV_TEXT_ALIGN_CENTER, 0);

  lv_obj_t* succSub = lv_label_create(paymentSuccessCard_);
  lv_label_set_text(succSub, "PAYMENT SUCCESSFUL");
  lv_obj_set_style_text_font(succSub, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(succSub, lv_color_hex(0x059669), 0);
  lv_obj_align(succSub, LV_ALIGN_BOTTOM_MID, 0, -10);

  // ==================== Industrial Front-Load Washer Dashboard (Page::Running) ====================
  configurePage(running_, 0x0B1522);
  lv_obj_set_style_bg_grad_color(running_.native(), lv_color_hex(0x162940), LV_PART_MAIN);
  lv_obj_set_style_bg_grad_dir(running_.native(), LV_GRAD_DIR_VER, LV_PART_MAIN);

  // LEFT SIDE: Realistic Industrial Stainless-Steel Front-Load Washer (206x292 at x=12, y=14)
  runningMachine_ = lv_obj_create(running_.native());
  lv_obj_set_size(runningMachine_, 206, 292);
  lv_obj_set_pos(runningMachine_, 12, 14);
  lv_obj_set_style_radius(runningMachine_, 14, 0);
  lv_obj_set_style_bg_color(runningMachine_, lv_color_hex(0xDCE4EC), 0);
  lv_obj_set_style_bg_grad_color(runningMachine_, lv_color_hex(0x9BA9B8), 0);
  lv_obj_set_style_bg_grad_dir(runningMachine_, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_border_width(runningMachine_, 3, 0);
  lv_obj_set_style_border_color(runningMachine_, lv_color_hex(0xF8FAFC), 0);
  lv_obj_set_style_shadow_width(runningMachine_, 24, 0);
  lv_obj_set_style_shadow_opa(runningMachine_, LV_OPA_60, 0);
  lv_obj_set_style_shadow_color(runningMachine_, lv_color_hex(0x000000), 0);
  lv_obj_set_style_shadow_ofs_y(runningMachine_, 6, 0);
  lv_obj_set_style_pad_all(runningMachine_, 0, 0);
  lv_obj_clear_flag(runningMachine_, LV_OBJ_FLAG_SCROLLABLE);

  // Industrial Top Control Header Panel
  lv_obj_t* indPanel = lv_obj_create(runningMachine_);
  lv_obj_set_size(indPanel, 190, 44);
  lv_obj_set_pos(indPanel, 5, 6);
  lv_obj_set_style_radius(indPanel, 8, 0);
  lv_obj_set_style_bg_color(indPanel, lv_color_hex(0x111C2A), 0);
  lv_obj_set_style_border_width(indPanel, 2, 0);
  lv_obj_set_style_border_color(indPanel, lv_color_hex(0x334155), 0);
  lv_obj_set_style_pad_all(indPanel, 0, 0);
  lv_obj_clear_flag(indPanel, LV_OBJ_FLAG_SCROLLABLE);

  // Soap Dispenser Drawer Slot (left of panel)
  lv_obj_t* drawerSlot = lv_obj_create(indPanel);
  lv_obj_set_size(drawerSlot, 46, 26);
  lv_obj_set_pos(drawerSlot, 6, 7);
  lv_obj_set_style_radius(drawerSlot, 4, 0);
  lv_obj_set_style_bg_color(drawerSlot, lv_color_hex(0x1E293B), 0);
  lv_obj_set_style_border_width(drawerSlot, 1, 0);
  lv_obj_set_style_border_color(drawerSlot, lv_color_hex(0x475569), 0);
  lv_obj_set_style_pad_all(drawerSlot, 0, 0);
  lv_obj_clear_flag(drawerSlot, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* drawerHandle = lv_obj_create(drawerSlot);
  lv_obj_set_size(drawerHandle, 28, 6);
  lv_obj_align(drawerHandle, LV_ALIGN_CENTER, 0, 2);
  lv_obj_set_style_radius(drawerHandle, 2, 0);
  lv_obj_set_style_bg_color(drawerHandle, lv_color_hex(0x94A3B8), 0);
  lv_obj_set_style_border_width(drawerHandle, 0, 0);

  // Brand Plate & Mini Cycle Screen (center of panel)
  lv_obj_t* brandLbl = lv_label_create(indPanel);
  lv_label_set_text(brandLbl, "HEAVY DUTY");
  lv_obj_set_style_text_font(brandLbl, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(brandLbl, lv_color_hex(0x38BDF8), 0);
  lv_obj_set_pos(brandLbl, 58, 12);

  // Pulsing Status LED + Metallic Rotary Dial (right of panel)
  runningStatusLed_ = lv_obj_create(indPanel);
  lv_obj_set_size(runningStatusLed_, 10, 10);
  lv_obj_set_pos(runningStatusLed_, 152, 15);
  lv_obj_set_style_radius(runningStatusLed_, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(runningStatusLed_, lv_color_hex(0x10B981), 0);
  lv_obj_set_style_shadow_width(runningStatusLed_, 8, 0);
  lv_obj_set_style_shadow_color(runningStatusLed_, lv_color_hex(0x10B981), 0);
  lv_obj_set_style_border_width(runningStatusLed_, 0, 0);

  lv_obj_t* rotaryKnob = lv_obj_create(indPanel);
  lv_obj_set_size(rotaryKnob, 20, 20);
  lv_obj_set_pos(rotaryKnob, 165, 10);
  lv_obj_set_style_radius(rotaryKnob, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(rotaryKnob, lv_color_hex(0xCBD5E1), 0);
  lv_obj_set_style_border_width(rotaryKnob, 2, 0);
  lv_obj_set_style_border_color(rotaryKnob, lv_color_hex(0x64748B), 0);

  // Heavy-Duty Chrome Outer Door Bezel (164x164 centered at y=58)
  lv_obj_t* outerDoor = lv_obj_create(runningMachine_);
  lv_obj_set_size(outerDoor, 164, 164);
  lv_obj_align(outerDoor, LV_ALIGN_TOP_MID, 0, 58);
  lv_obj_set_style_radius(outerDoor, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(outerDoor, lv_color_hex(0x64748B), 0);
  lv_obj_set_style_bg_grad_color(outerDoor, lv_color_hex(0xCBD5E1), 0);
  lv_obj_set_style_bg_grad_dir(outerDoor, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_border_width(outerDoor, 6, 0);
  lv_obj_set_style_border_color(outerDoor, lv_color_hex(0x334155), 0);
  lv_obj_set_style_shadow_width(outerDoor, 16, 0);
  lv_obj_set_style_shadow_opa(outerDoor, LV_OPA_50, 0);
  lv_obj_set_style_shadow_color(outerDoor, lv_color_hex(0x000000), 0);
  lv_obj_set_style_pad_all(outerDoor, 0, 0);
  lv_obj_clear_flag(outerDoor, LV_OBJ_FLAG_SCROLLABLE);

  // Industrial Door Hinge (left) & Heavy Lock Latch Handle (right)
  lv_obj_t* doorHinge = lv_obj_create(runningMachine_);
  lv_obj_set_size(doorHinge, 12, 38);
  lv_obj_set_pos(doorHinge, 12, 121);
  lv_obj_set_style_radius(doorHinge, 4, 0);
  lv_obj_set_style_bg_color(doorHinge, lv_color_hex(0x475569), 0);
  lv_obj_set_style_border_width(doorHinge, 1, 0);
  lv_obj_set_style_border_color(doorHinge, lv_color_hex(0x94A3B8), 0);

  lv_obj_t* doorHandle = lv_obj_create(runningMachine_);
  lv_obj_set_size(doorHandle, 14, 48);
  lv_obj_set_pos(doorHandle, 174, 116);
  lv_obj_set_style_radius(doorHandle, 5, 0);
  lv_obj_set_style_bg_color(doorHandle, lv_color_hex(0x1E293B), 0);
  lv_obj_set_style_border_width(doorHandle, 2, 0);
  lv_obj_set_style_border_color(doorHandle, lv_color_hex(0x94A3B8), 0);

  // Deep Glass Porthole Window (132x132 clipped circle inside outerDoor)
  lv_obj_t* glassWindow = lv_obj_create(outerDoor);
  lv_obj_set_size(glassWindow, 132, 132);
  lv_obj_center(glassWindow);
  lv_obj_set_style_radius(glassWindow, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(glassWindow, lv_color_hex(0x071324), 0);
  lv_obj_set_style_bg_grad_color(glassWindow, lv_color_hex(0x0F294A), 0);
  lv_obj_set_style_bg_grad_dir(glassWindow, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_border_width(glassWindow, 3, 0);
  lv_obj_set_style_border_color(glassWindow, lv_color_hex(0x94A3B8), 0);
  lv_obj_set_style_pad_all(glassWindow, 0, 0);
  lv_obj_set_style_clip_corner(glassWindow, true, 0);
  lv_obj_clear_flag(glassWindow, LV_OBJ_FLAG_SCROLLABLE);

  // Sloshing Back Water Wave inside Drum
  runningWaterWave2_ = lv_obj_create(glassWindow);
  lv_obj_set_size(runningWaterWave2_, 156, 86);
  lv_obj_set_pos(runningWaterWave2_, -12, 64);
  lv_obj_set_style_radius(runningWaterWave2_, 36, 0);
  lv_obj_set_style_bg_color(runningWaterWave2_, lv_color_hex(0x0284C7), 0);
  lv_obj_set_style_bg_opa(runningWaterWave2_, LV_OPA_70, 0);
  lv_obj_set_style_border_width(runningWaterWave2_, 0, 0);
  lv_obj_clear_flag(runningWaterWave2_, LV_OBJ_FLAG_SCROLLABLE);

  // 3 Tumbling Laundry/Lifter Paddles inside the Drum
  const uint32_t paddleColors[3] = {0x38BDF8, 0xFBBF24, 0xF8FAFC};
  for (uint8_t p = 0; p < 3; ++p) {
    runningPaddles_[p] = lv_obj_create(glassWindow);
    lv_obj_set_size(runningPaddles_[p], 24, 24);
    lv_obj_set_style_radius(runningPaddles_[p], 8, 0);
    lv_obj_set_style_bg_color(runningPaddles_[p], lv_color_hex(paddleColors[p]), 0);
    lv_obj_set_style_bg_opa(runningPaddles_[p], LV_OPA_80, 0);
    lv_obj_set_style_border_width(runningPaddles_[p], 2, 0);
    lv_obj_set_style_border_color(runningPaddles_[p], lv_color_hex(0xFFFFFF), 0);
    lv_obj_clear_flag(runningPaddles_[p], LV_OBJ_FLAG_SCROLLABLE);
  }

  // Sloshing Front Water Wave with White Foam Crest
  runningWaterWave1_ = lv_obj_create(glassWindow);
  lv_obj_set_size(runningWaterWave1_, 156, 82);
  lv_obj_set_pos(runningWaterWave1_, -12, 72);
  lv_obj_set_style_radius(runningWaterWave1_, 34, 0);
  lv_obj_set_style_bg_color(runningWaterWave1_, lv_color_hex(0x0EA5E9), 0);
  lv_obj_set_style_bg_grad_color(runningWaterWave1_, lv_color_hex(0x0369A1), 0);
  lv_obj_set_style_bg_grad_dir(runningWaterWave1_, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_bg_opa(runningWaterWave1_, LV_OPA_80, 0);
  lv_obj_set_style_border_width(runningWaterWave1_, 2, 0);
  lv_obj_set_style_border_color(runningWaterWave1_, lv_color_hex(0xBAE6FD), 0);
  lv_obj_clear_flag(runningWaterWave1_, LV_OBJ_FLAG_SCROLLABLE);

  // Outer High-Speed Spinning Stainless Drum Ring
  runningDrum_ = lv_arc_create(glassWindow);
  lv_obj_set_size(runningDrum_, 122, 122);
  lv_obj_center(runningDrum_);
  lv_arc_set_bg_angles(runningDrum_, 0, 360);
  lv_arc_set_angles(runningDrum_, 0, 220);
  lv_obj_set_style_arc_width(runningDrum_, 7, LV_PART_MAIN);
  lv_obj_set_style_arc_color(runningDrum_, lv_color_hex(0x1E293B), LV_PART_MAIN);
  lv_obj_set_style_arc_opa(runningDrum_, LV_OPA_40, LV_PART_MAIN);
  lv_obj_set_style_arc_width(runningDrum_, 7, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(runningDrum_, lv_color_hex(0x38BDF8), LV_PART_INDICATOR);
  lv_obj_set_style_arc_rounded(runningDrum_, true, LV_PART_INDICATOR);
  lv_obj_remove_style(runningDrum_, nullptr, LV_PART_KNOB);
  lv_obj_clear_flag(runningDrum_, LV_OBJ_FLAG_CLICKABLE);

  // Inner Counter-Rotating Vortex Ring
  runningInnerRing_ = lv_arc_create(glassWindow);
  lv_obj_set_size(runningInnerRing_, 92, 92);
  lv_obj_center(runningInnerRing_);
  lv_arc_set_bg_angles(runningInnerRing_, 0, 360);
  lv_arc_set_angles(runningInnerRing_, 0, 130);
  lv_obj_set_style_arc_width(runningInnerRing_, 4, LV_PART_MAIN);
  lv_obj_set_style_arc_opa(runningInnerRing_, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_arc_width(runningInnerRing_, 4, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(runningInnerRing_, lv_color_hex(0xE0F2FE), LV_PART_INDICATOR);
  lv_obj_set_style_arc_rounded(runningInnerRing_, true, LV_PART_INDICATOR);
  lv_obj_remove_style(runningInnerRing_, nullptr, LV_PART_KNOB);
  lv_obj_clear_flag(runningInnerRing_, LV_OBJ_FLAG_CLICKABLE);

  // 5 Suds / Foam Bubbles inside the Porthole Window
  for (uint8_t i = 0; i < 5; ++i) {
    runningBubbles_[i] = createDot(glassWindow, 8 + (i % 3) * 3, 0xE0F2FE);
    lv_obj_set_style_bg_opa(runningBubbles_[i], LV_OPA_80, 0);
  }

  // Bottom Industrial Kickplate Grille with 4 Louver Vents + Drain Filter Cap
  lv_obj_t* kickPlate = lv_obj_create(runningMachine_);
  lv_obj_set_size(kickPlate, 188, 44);
  lv_obj_align(kickPlate, LV_ALIGN_BOTTOM_MID, 0, -8);
  lv_obj_set_style_radius(kickPlate, 6, 0);
  lv_obj_set_style_bg_color(kickPlate, lv_color_hex(0x64748B), 0);
  lv_obj_set_style_border_width(kickPlate, 1, 0);
  lv_obj_set_style_border_color(kickPlate, lv_color_hex(0x475569), 0);
  lv_obj_set_style_pad_all(kickPlate, 0, 0);
  lv_obj_clear_flag(kickPlate, LV_OBJ_FLAG_SCROLLABLE);

  for (uint8_t v = 0; v < 3; ++v) {
    lv_obj_t* vent = lv_obj_create(kickPlate);
    lv_obj_set_size(vent, 120, 4);
    lv_obj_set_pos(vent, 10, 9 + v * 10);
    lv_obj_set_style_radius(vent, 2, 0);
    lv_obj_set_style_bg_color(vent, lv_color_hex(0x1E293B), 0);
    lv_obj_set_style_border_width(vent, 0, 0);
  }

  lv_obj_t* drainCap = lv_obj_create(kickPlate);
  lv_obj_set_size(drainCap, 28, 28);
  lv_obj_align(drainCap, LV_ALIGN_RIGHT_MID, -10, 0);
  lv_obj_set_style_radius(drainCap, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(drainCap, lv_color_hex(0x334155), 0);
  lv_obj_set_style_border_width(drainCap, 2, 0);
  lv_obj_set_style_border_color(drainCap, lv_color_hex(0x94A3B8), 0);

  // RIGHT SIDE: Industrial Digital Telemetry & Countdown Console Card (240x292 at x=228, y=14)
  lv_obj_t* runConsole = lv_obj_create(running_.native());
  lv_obj_set_size(runConsole, 240, 292);
  lv_obj_set_pos(runConsole, 228, 14);
  lv_obj_set_style_radius(runConsole, 14, 0);
  lv_obj_set_style_bg_color(runConsole, lv_color_hex(0x111E2E), 0);
  lv_obj_set_style_bg_grad_color(runConsole, lv_color_hex(0x0B1420), 0);
  lv_obj_set_style_bg_grad_dir(runConsole, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_border_width(runConsole, 2, 0);
  lv_obj_set_style_border_color(runConsole, lv_color_hex(0x263B54), 0);
  lv_obj_set_style_shadow_width(runConsole, 20, 0);
  lv_obj_set_style_shadow_opa(runConsole, LV_OPA_50, 0);
  lv_obj_set_style_shadow_color(runConsole, lv_color_hex(0x000000), 0);
  lv_obj_set_style_pad_all(runConsole, 0, 0);
  lv_obj_clear_flag(runConsole, LV_OBJ_FLAG_SCROLLABLE);

  // Active Temperature Mode Badge Pill at top of Console
  runningTempPill_ = lv_obj_create(runConsole);
  lv_obj_set_size(runningTempPill_, 216, 38);
  lv_obj_align(runningTempPill_, LV_ALIGN_TOP_MID, 0, 10);
  lv_obj_set_style_radius(runningTempPill_, 10, 0);
  lv_obj_set_style_bg_color(runningTempPill_, lv_color_hex(0x0284C7), 0);
  lv_obj_set_style_border_width(runningTempPill_, 1, 0);
  lv_obj_set_style_border_color(runningTempPill_, lv_color_hex(0x7DD3FC), 0);
  lv_obj_set_style_pad_all(runningTempPill_, 0, 0);
  lv_obj_clear_flag(runningTempPill_, LV_OBJ_FLAG_SCROLLABLE);

  runningTempLabel_ = lv_label_create(runningTempPill_);
  lv_label_set_text(runningTempLabel_, shapeLaoText("ໂໝດຊັກ: ນ້ຳເຢັນ COLD").c_str());
  lv_obj_set_style_text_font(runningTempLabel_, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(runningTempLabel_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_center(runningTempLabel_);

  // Large Industrial Seven-Segment Style Digital Countdown Screen
  lv_obj_t* runningScreen = lv_obj_create(runConsole);
  lv_obj_set_size(runningScreen, 216, 102);
  lv_obj_align(runningScreen, LV_ALIGN_TOP_MID, 0, 56);
  lv_obj_set_style_radius(runningScreen, 10, 0);
  lv_obj_set_style_bg_color(runningScreen, lv_color_hex(0x060D16), 0);
  lv_obj_set_style_border_width(runningScreen, 2, 0);
  lv_obj_set_style_border_color(runningScreen, lv_color_hex(0x1E3A5F), 0);
  lv_obj_set_style_pad_all(runningScreen, 0, 0);
  lv_obj_clear_flag(runningScreen, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* remHeader = lv_label_create(runningScreen);
  lv_label_set_text(remHeader, "TIME REMAINING (MM:SS)");
  lv_obj_set_style_text_font(remHeader, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(remHeader, lv_color_hex(0x64748B), 0);
  lv_obj_align(remHeader, LV_ALIGN_TOP_MID, 0, 6);

  countdownText_.parent(running_);
  lv_obj_set_parent(countdownText_.native(), runningScreen);
  countdownText_.font(&lv_font_montserrat_48);
  countdownText_.textColor(0x00F0FF);
  countdownText_.text("00:00");
  countdownText_.align(Align::BottomCenter, 0, -6);

  // Animated Wash Progress Bar
  runningProgressBar_ = lv_bar_create(runConsole);
  lv_obj_set_size(runningProgressBar_, 216, 12);
  lv_obj_align(runningProgressBar_, LV_ALIGN_TOP_MID, 0, 168);
  lv_bar_set_range(runningProgressBar_, 0, 100);
  lv_bar_set_value(runningProgressBar_, 50, LV_ANIM_OFF);
  lv_obj_set_style_radius(runningProgressBar_, 6, LV_PART_MAIN);
  lv_obj_set_style_bg_color(runningProgressBar_, lv_color_hex(0x1E293B), LV_PART_MAIN);
  lv_obj_set_style_radius(runningProgressBar_, 6, LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(runningProgressBar_, lv_color_hex(0x06B6D4), LV_PART_INDICATOR);
  lv_obj_set_style_bg_grad_color(runningProgressBar_, lv_color_hex(0x10B981), LV_PART_INDICATOR);
  lv_obj_set_style_bg_grad_dir(runningProgressBar_, LV_GRAD_DIR_HOR, LV_PART_INDICATOR);

  // Lao & English Status Text inside Console
  runningText_.parent(running_);
  lv_obj_set_parent(runningText_.native(), runConsole);
  runningText_.font(&notosanslao_shaped_20);
  runningText_.textColor(0xE2E8F0);
  runningText_.size(220, 56);
  runningText_.align(Align::BottomCenter, 0, -32);
  lv_obj_set_style_text_align(runningText_.native(), LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_line_space(runningText_.native(), 2, 0);

  lv_obj_t* indSub = lv_label_create(runConsole);
  lv_label_set_text(indSub, "WASHING IN PROGRESS");
  lv_obj_set_style_text_font(indSub, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(indSub, lv_color_hex(0x10B981), 0);
  lv_obj_align(indSub, LV_ALIGN_BOTTOM_MID, 0, -10);

  configurePage(success_, 0xF3FAFD); // Same light background as running page
  successMachine_ = createWasherMachine(success_.native(), 155, 30, 170, 202, 0xFFFFFF, &successDrum_);
  
  // Glowing emerald indicator arc on success drum
  lv_obj_set_style_arc_opa(successDrum_, LV_OPA_COVER, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(successDrum_, lv_color_hex(0x12B76A), LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(successDrum_, lv_color_hex(0xD1FAE5), LV_PART_MAIN);

  // Pulsing halo ring inside success drum
  successHalo_ = lv_obj_create(successDrum_);
  lv_obj_set_size(successHalo_, 96, 96);
  lv_obj_align(successHalo_, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_radius(successHalo_, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(successHalo_, lv_color_hex(0xA7F3D0), 0);
  lv_obj_set_style_bg_opa(successHalo_, LV_OPA_60, 0);
  lv_obj_set_style_border_width(successHalo_, 0, 0);
  lv_obj_clear_flag(successHalo_, LV_OBJ_FLAG_SCROLLABLE);

  // Solid green circle inside success drum
  lv_obj_t* successCircle = lv_obj_create(successDrum_);
  lv_obj_set_size(successCircle, 78, 78);
  lv_obj_align(successCircle, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_radius(successCircle, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_opa(successCircle, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_color(successCircle, lv_color_hex(0x12B76A), 0);
  lv_obj_set_style_border_width(successCircle, 2, 0);
  lv_obj_set_style_border_color(successCircle, lv_color_hex(0xFFFFFF), 0);
  lv_obj_clear_flag(successCircle, LV_OBJ_FLAG_SCROLLABLE);

  // Large white checkmark in the center of the green circle
  successIcon_.parent(success_);
  lv_obj_set_parent(successIcon_.native(), successCircle);
  successIcon_.font(&lv_font_montserrat_36);
  successIcon_.textColor(0xFFFFFF);
  successIcon_.text(LV_SYMBOL_OK);
  successIcon_.align(Align::Center, 0, 0);

  // Floating celebration sparkles around the washer machine on Success page
  const uint32_t winSparkColors[4] = {0x12B76A, 0xFFD34E, 0x38BDF8, 0x10B981};
  for (uint8_t i = 0; i < 4; ++i) {
    successSparks_[i] = createDot(success_.native(), 12 + (i % 2) * 3, winSparkColors[i]);
  }

  successText_.parent(success_);
  successText_.font(&notosanslao_shaped_20);
  successText_.textColor(0x0B2239);
  successText_.size(460, 48);
  successText_.align(Align::BottomCenter, 0, -24);
  lv_obj_set_style_text_align(successText_.native(), LV_TEXT_ALIGN_CENTER, 0);

  // ==================== Industrial Out-of-Service / Standby Dashboard (Page::Pause) ====================
  configurePage(pause_, 0x0B1522);
  lv_obj_set_style_bg_grad_color(pause_.native(), lv_color_hex(0x1F1218), LV_PART_MAIN);
  lv_obj_set_style_bg_grad_dir(pause_.native(), LV_GRAD_DIR_VER, LV_PART_MAIN);

  // LEFT SIDE: Realistic Industrial Stainless-Steel Washer in Standby/Locked State (206x292 at x=12, y=14)
  pauseMachine_ = lv_obj_create(pause_.native());
  lv_obj_set_size(pauseMachine_, 206, 292);
  lv_obj_set_pos(pauseMachine_, 12, 14);
  lv_obj_set_style_radius(pauseMachine_, 14, 0);
  lv_obj_set_style_bg_color(pauseMachine_, lv_color_hex(0xDCE4EC), 0);
  lv_obj_set_style_bg_grad_color(pauseMachine_, lv_color_hex(0x9BA9B8), 0);
  lv_obj_set_style_bg_grad_dir(pauseMachine_, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_border_width(pauseMachine_, 3, 0);
  lv_obj_set_style_border_color(pauseMachine_, lv_color_hex(0xF8FAFC), 0);
  lv_obj_set_style_shadow_width(pauseMachine_, 24, 0);
  lv_obj_set_style_shadow_opa(pauseMachine_, LV_OPA_60, 0);
  lv_obj_set_style_shadow_color(pauseMachine_, lv_color_hex(0x000000), 0);
  lv_obj_set_style_shadow_ofs_y(pauseMachine_, 6, 0);
  lv_obj_set_style_pad_all(pauseMachine_, 0, 0);
  lv_obj_clear_flag(pauseMachine_, LV_OBJ_FLAG_SCROLLABLE);

  // Industrial Top Control Header Panel
  lv_obj_t* pIndPanel = lv_obj_create(pauseMachine_);
  lv_obj_set_size(pIndPanel, 190, 44);
  lv_obj_set_pos(pIndPanel, 5, 6);
  lv_obj_set_style_radius(pIndPanel, 8, 0);
  lv_obj_set_style_bg_color(pIndPanel, lv_color_hex(0x1A1118), 0);
  lv_obj_set_style_border_width(pIndPanel, 2, 0);
  lv_obj_set_style_border_color(pIndPanel, lv_color_hex(0x475569), 0);
  lv_obj_set_style_pad_all(pIndPanel, 0, 0);
  lv_obj_clear_flag(pIndPanel, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* pDrawerSlot = lv_obj_create(pIndPanel);
  lv_obj_set_size(pDrawerSlot, 46, 26);
  lv_obj_set_pos(pDrawerSlot, 6, 7);
  lv_obj_set_style_radius(pDrawerSlot, 4, 0);
  lv_obj_set_style_bg_color(pDrawerSlot, lv_color_hex(0x1E293B), 0);
  lv_obj_set_style_border_width(pDrawerSlot, 1, 0);
  lv_obj_set_style_border_color(pDrawerSlot, lv_color_hex(0x475569), 0);
  lv_obj_set_style_pad_all(pDrawerSlot, 0, 0);
  lv_obj_clear_flag(pDrawerSlot, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* pDrawerHandle = lv_obj_create(pDrawerSlot);
  lv_obj_set_size(pDrawerHandle, 28, 6);
  lv_obj_align(pDrawerHandle, LV_ALIGN_CENTER, 0, 2);
  lv_obj_set_style_radius(pDrawerHandle, 2, 0);
  lv_obj_set_style_bg_color(pDrawerHandle, lv_color_hex(0x94A3B8), 0);
  lv_obj_set_style_border_width(pDrawerHandle, 0, 0);

  lv_obj_t* pBrandLbl = lv_label_create(pIndPanel);
  lv_label_set_text(pBrandLbl, "STANDBY");
  lv_obj_set_style_text_font(pBrandLbl, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(pBrandLbl, lv_color_hex(0xF59E0B), 0);
  lv_obj_set_pos(pBrandLbl, 66, 12);

  pauseStatusLed_ = lv_obj_create(pIndPanel);
  lv_obj_set_size(pauseStatusLed_, 10, 10);
  lv_obj_set_pos(pauseStatusLed_, 152, 15);
  lv_obj_set_style_radius(pauseStatusLed_, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(pauseStatusLed_, lv_color_hex(0xEF4444), 0);
  lv_obj_set_style_shadow_width(pauseStatusLed_, 10, 0);
  lv_obj_set_style_shadow_color(pauseStatusLed_, lv_color_hex(0xEF4444), 0);
  lv_obj_set_style_border_width(pauseStatusLed_, 0, 0);

  lv_obj_t* pRotaryKnob = lv_obj_create(pIndPanel);
  lv_obj_set_size(pRotaryKnob, 20, 20);
  lv_obj_set_pos(pRotaryKnob, 165, 10);
  lv_obj_set_style_radius(pRotaryKnob, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(pRotaryKnob, lv_color_hex(0xCBD5E1), 0);
  lv_obj_set_style_border_width(pRotaryKnob, 2, 0);
  lv_obj_set_style_border_color(pRotaryKnob, lv_color_hex(0x64748B), 0);

  // Heavy-Duty Chrome Outer Door Bezel (164x164 centered at y=58)
  lv_obj_t* pOuterDoor = lv_obj_create(pauseMachine_);
  lv_obj_set_size(pOuterDoor, 164, 164);
  lv_obj_align(pOuterDoor, LV_ALIGN_TOP_MID, 0, 58);
  lv_obj_set_style_radius(pOuterDoor, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(pOuterDoor, lv_color_hex(0x64748B), 0);
  lv_obj_set_style_bg_grad_color(pOuterDoor, lv_color_hex(0xCBD5E1), 0);
  lv_obj_set_style_bg_grad_dir(pOuterDoor, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_border_width(pOuterDoor, 6, 0);
  lv_obj_set_style_border_color(pOuterDoor, lv_color_hex(0x334155), 0);
  lv_obj_set_style_shadow_width(pOuterDoor, 16, 0);
  lv_obj_set_style_shadow_opa(pOuterDoor, LV_OPA_50, 0);
  lv_obj_set_style_shadow_color(pOuterDoor, lv_color_hex(0x000000), 0);
  lv_obj_set_style_pad_all(pOuterDoor, 0, 0);
  lv_obj_clear_flag(pOuterDoor, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* pDoorHinge = lv_obj_create(pauseMachine_);
  lv_obj_set_size(pDoorHinge, 12, 38);
  lv_obj_set_pos(pDoorHinge, 12, 121);
  lv_obj_set_style_radius(pDoorHinge, 4, 0);
  lv_obj_set_style_bg_color(pDoorHinge, lv_color_hex(0x475569), 0);
  lv_obj_set_style_border_width(pDoorHinge, 1, 0);
  lv_obj_set_style_border_color(pDoorHinge, lv_color_hex(0x94A3B8), 0);

  lv_obj_t* pDoorHandle = lv_obj_create(pauseMachine_);
  lv_obj_set_size(pDoorHandle, 14, 48);
  lv_obj_set_pos(pDoorHandle, 174, 116);
  lv_obj_set_style_radius(pDoorHandle, 5, 0);
  lv_obj_set_style_bg_color(pDoorHandle, lv_color_hex(0x1E293B), 0);
  lv_obj_set_style_border_width(pDoorHandle, 2, 0);
  lv_obj_set_style_border_color(pDoorHandle, lv_color_hex(0x94A3B8), 0);

  // Deep Crimson-Tinted Porthole Window (132x132 inside pOuterDoor)
  lv_obj_t* pGlassWindow = lv_obj_create(pOuterDoor);
  lv_obj_set_size(pGlassWindow, 132, 132);
  lv_obj_center(pGlassWindow);
  lv_obj_set_style_radius(pGlassWindow, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(pGlassWindow, lv_color_hex(0x160910), 0);
  lv_obj_set_style_bg_grad_color(pGlassWindow, lv_color_hex(0x2E111D), 0);
  lv_obj_set_style_bg_grad_dir(pGlassWindow, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_border_width(pGlassWindow, 3, 0);
  lv_obj_set_style_border_color(pGlassWindow, lv_color_hex(0x94A3B8), 0);
  lv_obj_set_style_pad_all(pGlassWindow, 0, 0);
  lv_obj_set_style_clip_corner(pGlassWindow, true, 0);
  lv_obj_clear_flag(pGlassWindow, LV_OBJ_FLAG_SCROLLABLE);

  // Expanding Crimson Ripple Halo inside Porthole
  pauseHalo_ = lv_obj_create(pGlassWindow);
  lv_obj_set_size(pauseHalo_, 104, 104);
  lv_obj_center(pauseHalo_);
  lv_obj_set_style_radius(pauseHalo_, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(pauseHalo_, lv_color_hex(0xEF4444), 0);
  lv_obj_set_style_bg_opa(pauseHalo_, LV_OPA_30, 0);
  lv_obj_set_style_border_width(pauseHalo_, 2, 0);
  lv_obj_set_style_border_color(pauseHalo_, lv_color_hex(0xF87171), 0);
  lv_obj_clear_flag(pauseHalo_, LV_OBJ_FLAG_SCROLLABLE);

  // Outer Counter-Rotating Warning Arc (Crimson)
  pauseDrum_ = lv_arc_create(pGlassWindow);
  lv_obj_set_size(pauseDrum_, 122, 122);
  lv_obj_center(pauseDrum_);
  lv_arc_set_bg_angles(pauseDrum_, 0, 360);
  lv_arc_set_angles(pauseDrum_, 0, 200);
  lv_obj_set_style_arc_width(pauseDrum_, 7, LV_PART_MAIN);
  lv_obj_set_style_arc_color(pauseDrum_, lv_color_hex(0x3B1522), LV_PART_MAIN);
  lv_obj_set_style_arc_width(pauseDrum_, 7, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(pauseDrum_, lv_color_hex(0xEF4444), LV_PART_INDICATOR);
  lv_obj_set_style_arc_rounded(pauseDrum_, true, LV_PART_INDICATOR);
  lv_obj_remove_style(pauseDrum_, nullptr, LV_PART_KNOB);
  lv_obj_clear_flag(pauseDrum_, LV_OBJ_FLAG_CLICKABLE);

  // Inner Counter-Rotating Caution Arc (Amber Gold)
  pauseInnerRing_ = lv_arc_create(pGlassWindow);
  lv_obj_set_size(pauseInnerRing_, 98, 98);
  lv_obj_center(pauseInnerRing_);
  lv_arc_set_bg_angles(pauseInnerRing_, 0, 360);
  lv_arc_set_angles(pauseInnerRing_, 0, 130);
  lv_obj_set_style_arc_width(pauseInnerRing_, 5, LV_PART_MAIN);
  lv_obj_set_style_arc_opa(pauseInnerRing_, LV_OPA_TRANSP, LV_PART_MAIN);
  lv_obj_set_style_arc_width(pauseInnerRing_, 5, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(pauseInnerRing_, lv_color_hex(0xF59E0B), LV_PART_INDICATOR);
  lv_obj_set_style_arc_rounded(pauseInnerRing_, true, LV_PART_INDICATOR);
  lv_obj_remove_style(pauseInnerRing_, nullptr, LV_PART_KNOB);
  lv_obj_clear_flag(pauseInnerRing_, LV_OBJ_FLAG_CLICKABLE);

  // Central Pulsing Crimson Warning Shield Badge inside Porthole
  pauseCircle_ = lv_obj_create(pGlassWindow);
  lv_obj_set_size(pauseCircle_, 68, 68);
  lv_obj_center(pauseCircle_);
  lv_obj_set_style_radius(pauseCircle_, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_opa(pauseCircle_, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_color(pauseCircle_, lv_color_hex(0xDC2626), 0);
  lv_obj_set_style_bg_grad_color(pauseCircle_, lv_color_hex(0x991B1B), 0);
  lv_obj_set_style_bg_grad_dir(pauseCircle_, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_border_width(pauseCircle_, 3, 0);
  lv_obj_set_style_border_color(pauseCircle_, lv_color_hex(0xFCA5A5), 0);
  lv_obj_set_style_shadow_width(pauseCircle_, 14, 0);
  lv_obj_set_style_shadow_color(pauseCircle_, lv_color_hex(0xEF4444), 0);
  lv_obj_set_style_pad_all(pauseCircle_, 0, 0);
  lv_obj_clear_flag(pauseCircle_, LV_OBJ_FLAG_SCROLLABLE);

  pauseIcon_.parent(pause_);
  lv_obj_set_parent(pauseIcon_.native(), pauseCircle_);
  pauseIcon_.font(&lv_font_montserrat_36);
  pauseIcon_.textColor(0xFFFFFF);
  pauseIcon_.text(LV_SYMBOL_WARNING);
  pauseIcon_.align(Align::Center, 0, -2);

  // Bottom Industrial Kickplate Grille
  lv_obj_t* pKickPlate = lv_obj_create(pauseMachine_);
  lv_obj_set_size(pKickPlate, 188, 44);
  lv_obj_align(pKickPlate, LV_ALIGN_BOTTOM_MID, 0, -8);
  lv_obj_set_style_radius(pKickPlate, 6, 0);
  lv_obj_set_style_bg_color(pKickPlate, lv_color_hex(0x64748B), 0);
  lv_obj_set_style_border_width(pKickPlate, 1, 0);
  lv_obj_set_style_border_color(pKickPlate, lv_color_hex(0x475569), 0);
  lv_obj_set_style_pad_all(pKickPlate, 0, 0);
  lv_obj_clear_flag(pKickPlate, LV_OBJ_FLAG_SCROLLABLE);

  for (uint8_t v = 0; v < 3; ++v) {
    lv_obj_t* vent = lv_obj_create(pKickPlate);
    lv_obj_set_size(vent, 120, 4);
    lv_obj_set_pos(vent, 10, 9 + v * 10);
    lv_obj_set_style_radius(vent, 2, 0);
    lv_obj_set_style_bg_color(vent, lv_color_hex(0x1E293B), 0);
    lv_obj_set_style_border_width(vent, 0, 0);
  }

  lv_obj_t* pDrainCap = lv_obj_create(pKickPlate);
  lv_obj_set_size(pDrainCap, 28, 28);
  lv_obj_align(pDrainCap, LV_ALIGN_RIGHT_MID, -10, 0);
  lv_obj_set_style_radius(pDrainCap, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(pDrainCap, lv_color_hex(0x334155), 0);
  lv_obj_set_style_border_width(pDrainCap, 2, 0);
  lv_obj_set_style_border_color(pDrainCap, lv_color_hex(0x94A3B8), 0);

  // RIGHT SIDE: Industrial Caution & Auto-Recovery Telemetry Console (240x292 at x=228, y=14)
  pauseConsole_ = lv_obj_create(pause_.native());
  lv_obj_set_size(pauseConsole_, 240, 292);
  lv_obj_set_pos(pauseConsole_, 228, 14);
  lv_obj_set_style_radius(pauseConsole_, 14, 0);
  lv_obj_set_style_bg_color(pauseConsole_, lv_color_hex(0x18111A), 0);
  lv_obj_set_style_bg_grad_color(pauseConsole_, lv_color_hex(0x0E0A12), 0);
  lv_obj_set_style_bg_grad_dir(pauseConsole_, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_border_width(pauseConsole_, 2, 0);
  lv_obj_set_style_border_color(pauseConsole_, lv_color_hex(0xEF4444), 0);
  lv_obj_set_style_shadow_width(pauseConsole_, 20, 0);
  lv_obj_set_style_shadow_opa(pauseConsole_, LV_OPA_50, 0);
  lv_obj_set_style_shadow_color(pauseConsole_, lv_color_hex(0x000000), 0);
  lv_obj_set_style_pad_all(pauseConsole_, 0, 0);
  lv_obj_clear_flag(pauseConsole_, LV_OBJ_FLAG_SCROLLABLE);

  // Top Alert Banner Pill inside Console
  lv_obj_t* pAlertPill = lv_obj_create(pauseConsole_);
  lv_obj_set_size(pAlertPill, 216, 36);
  lv_obj_align(pAlertPill, LV_ALIGN_TOP_MID, 0, 10);
  lv_obj_set_style_radius(pAlertPill, 10, 0);
  lv_obj_set_style_bg_color(pAlertPill, lv_color_hex(0xB91C1C), 0);
  lv_obj_set_style_border_width(pAlertPill, 1, 0);
  lv_obj_set_style_border_color(pAlertPill, lv_color_hex(0xFCA5A5), 0);
  lv_obj_set_style_pad_all(pAlertPill, 0, 0);
  lv_obj_clear_flag(pAlertPill, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* pAlertLbl = lv_label_create(pAlertPill);
  lv_label_set_text(pAlertLbl, LV_SYMBOL_WARNING "  OUT OF SERVICE");
  lv_obj_set_style_text_font(pAlertLbl, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(pAlertLbl, lv_color_hex(0xFFFFFF), 0);
  lv_obj_center(pAlertLbl);

  // Digital Telemetry Screen showing "HOLD" & Reconnection Radar
  lv_obj_t* pScreen = lv_obj_create(pauseConsole_);
  lv_obj_set_size(pScreen, 216, 114);
  lv_obj_align(pScreen, LV_ALIGN_TOP_MID, 0, 54);
  lv_obj_set_style_radius(pScreen, 10, 0);
  lv_obj_set_style_bg_color(pScreen, lv_color_hex(0x09060C), 0);
  lv_obj_set_style_border_width(pScreen, 2, 0);
  lv_obj_set_style_border_color(pScreen, lv_color_hex(0x4C1D24), 0);
  lv_obj_set_style_pad_all(pScreen, 0, 0);
  lv_obj_clear_flag(pScreen, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* pScreenHdr = lv_label_create(pScreen);
  lv_label_set_text(pScreenHdr, "SYSTEM STATUS");
  lv_obj_set_style_text_font(pScreenHdr, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(pScreenHdr, lv_color_hex(0x94A3B8), 0);
  lv_obj_align(pScreenHdr, LV_ALIGN_TOP_MID, 0, 6);

  lv_obj_t* pHoldDigits = lv_label_create(pScreen);
  lv_label_set_text(pHoldDigits, "HOLD");
  lv_obj_set_style_text_font(pHoldDigits, &lv_font_montserrat_36, 0);
  lv_obj_set_style_text_color(pHoldDigits, lv_color_hex(0xF59E0B), 0);
  lv_obj_align(pHoldDigits, LV_ALIGN_CENTER, 0, -2);

  // 4 Animated Signal Search / Heartbeat Dots at bottom of Digital Screen
  for (uint8_t d = 0; d < 4; ++d) {
    pauseRadarDots_[d] = lv_obj_create(pScreen);
    lv_obj_set_size(pauseRadarDots_[d], 28, 7);
    lv_obj_set_pos(pauseRadarDots_[d], 36 + d * 38, 94);
    lv_obj_set_style_radius(pauseRadarDots_[d], 3, 0);
    lv_obj_set_style_bg_color(pauseRadarDots_[d], lv_color_hex(0xF59E0B), 0);
    lv_obj_set_style_bg_opa(pauseRadarDots_[d], LV_OPA_30, 0);
    lv_obj_set_style_border_width(pauseRadarDots_[d], 0, 0);
    lv_obj_clear_flag(pauseRadarDots_[d], LV_OBJ_FLAG_SCROLLABLE);
  }

  // Lao Main Status Text ("ຢຸດໃຫ້ບໍລິການຊົ່ວຄາວ")
  pauseText_.parent(pause_);
  lv_obj_set_parent(pauseText_.native(), pauseConsole_);
  pauseText_.font(&notosanslao_shaped_20);
  pauseText_.textColor(0xFFFFFF);
  pauseText_.size(220, 34);
  pauseText_.align(Align::BottomCenter, 0, -72);
  lv_obj_set_style_text_align(pauseText_.native(), LV_TEXT_ALIGN_CENTER, 0);

  // Lao Secondary Helpful Message ("ກະລຸນາລໍຖ້າ...")
  lv_obj_t* pWaitLao = lv_label_create(pauseConsole_);
  lv_label_set_text(pWaitLao, shapeLaoText("ກະລຸນາລໍຖ້າ...").c_str());
  lv_obj_set_style_text_font(pWaitLao, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(pWaitLao, lv_color_hex(0xFBBF24), 0);
  lv_obj_align(pWaitLao, LV_ALIGN_BOTTOM_MID, 0, -38);

  lv_obj_t* pEngSub = lv_label_create(pauseConsole_);
  lv_label_set_text(pEngSub, "TEMPORARILY CLOSED");
  lv_obj_set_style_text_font(pEngSub, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(pEngSub, lv_color_hex(0xF87171), 0);
  lv_obj_align(pEngSub, LV_ALIGN_BOTTOM_MID, 0, -10);
}

void WasherView::buildDryerGroup() {
  dryerGroup_ = lv_obj_create(select_.native());
  lv_obj_set_size(dryerGroup_, 480, 258);
  lv_obj_set_pos(dryerGroup_, 0, 60);
  lv_obj_set_style_bg_opa(dryerGroup_, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(dryerGroup_, 0, 0);
  lv_obj_set_style_pad_all(dryerGroup_, 0, 0);
  lv_obj_clear_flag(dryerGroup_, LV_OBJ_FLAG_SCROLLABLE);

  // Style 2: Split Upper Status & Control Card + Detached Giant 3D Tactile Push-Button at bottom
  // Palette: Upper Cabinet = Crimson Red (0xFFF0F0 / 0xD32F2F), Lower Cabinet = Golden Yellow (0xFFFCE5 / 0xFFB300)
  const char* cabTitles[2] = {"ຕູ້ອົບເທິງ", "ຕູ້ອົບລຸ່ມ"};
  const uint32_t cardBgs[2]       = {0xFFF0F0, 0xFFFCE5};
  const uint32_t cardBorders[2]   = {0xD32F2F, 0xFFB300};
  const uint32_t badgeBgs[2]      = {0xD32F2F, 0xFFB300};
  const uint32_t badgeTxtCols[2]  = {0xFFFFFF, 0x4A3500};
  const uint32_t titleCols[2]     = {0xB71C1C, 0x8D4004};
  const uint32_t stBoxBorders[2]  = {0xFFCDD2, 0xFFE082};
  const uint32_t ringBgs[2]       = {0xFFEBEE, 0xFFF8E1};
  const uint32_t btn3dShadows[2]  = {0x7F0000, 0x8D4004};
  const uint32_t btnTopCols[2]    = {0xEF5350, 0xFFCA28};
  const uint32_t btnBotCols[2]    = {0xD32F2F, 0xFFA000};
  const uint32_t btnBorders[2]    = {0xFFCDD2, 0xFFECB3};
  const uint32_t btnTitleCols[2]  = {0xFFFFFF, 0x3E2723};

  for (uint8_t cab = 0; cab < 2; ++cab) {
    const int xPos = (cab == 0) ? 8 : 248;

    // 1. UPPER STATUS & CONTROL CARD (224 x 150 at y = 2)
    lv_obj_t* card = lv_obj_create(dryerGroup_);
    dryerCabCard_[cab] = card;
    lv_obj_set_size(card, 224, 150);
    lv_obj_set_pos(card, xPos, 2);
    lv_obj_set_style_radius(card, 14, 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(cardBgs[cab]), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(cardBorders[cab]), 0);
    lv_obj_set_style_shadow_width(card, 10, 0);
    lv_obj_set_style_shadow_opa(card, LV_OPA_20, 0);
    lv_obj_set_style_shadow_color(card, lv_color_hex(0x0B2239), 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    // Top Header Bar inside Card: [#No Badge] + [Title] + [Status Pill]
    lv_obj_t* numBadge = lv_obj_create(card);
    dryerNumBadge_[cab] = numBadge;
    lv_obj_set_size(numBadge, 36, 24);
    lv_obj_set_pos(numBadge, 6, 5);
    lv_obj_set_style_radius(numBadge, 7, 0);
    lv_obj_set_style_bg_color(numBadge, lv_color_hex(badgeBgs[cab]), 0);
    lv_obj_set_style_bg_opa(numBadge, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(numBadge, 0, 0);
    lv_obj_set_style_pad_all(numBadge, 0, 0);
    lv_obj_clear_flag(numBadge, LV_OBJ_FLAG_SCROLLABLE);

    dryerNumLabel_[cab] = lv_label_create(numBadge);
    String initNo = "#" + ((settings_ && !settings_->dryerNo[cab].isEmpty()) ? settings_->dryerNo[cab] : String(cab + 1));
    lv_label_set_text(dryerNumLabel_[cab], initNo.c_str());
    lv_obj_set_style_text_font(dryerNumLabel_[cab], &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(dryerNumLabel_[cab], lv_color_hex(badgeTxtCols[cab]), 0);
    lv_obj_center(dryerNumLabel_[cab]);

    lv_obj_t* hdrLbl = lv_label_create(card);
    dryerHeaderPill_[cab] = hdrLbl;
    lv_label_set_text(hdrLbl, shapeLaoText(cabTitles[cab]).c_str());
    lv_obj_set_style_text_font(hdrLbl, &notosanslao_shaped_20, 0);
    lv_obj_set_style_text_color(hdrLbl, lv_color_hex(titleCols[cab]), 0);
    lv_obj_set_pos(hdrLbl, 46, 6);

    lv_obj_t* stPill = lv_obj_create(card);
    lv_obj_set_size(stPill, 74, 24);
    lv_obj_set_pos(stPill, 142, 5);
    lv_obj_set_style_radius(stPill, 12, 0);
    lv_obj_set_style_bg_color(stPill, lv_color_hex(0x2E7D32), 0);
    lv_obj_set_style_bg_opa(stPill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(stPill, 0, 0);
    lv_obj_set_style_pad_all(stPill, 0, 0);
    lv_obj_clear_flag(stPill, LV_OBJ_FLAG_SCROLLABLE);

    dryerStatusBadge_[cab] = lv_label_create(stPill);
    lv_label_set_text(dryerStatusBadge_[cab], shapeLaoText("ພ້ອມອົບ").c_str());
    lv_obj_set_style_text_font(dryerStatusBadge_[cab], &notosanslao_shaped_20, 0);
    lv_obj_set_style_text_color(dryerStatusBadge_[cab], lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(dryerStatusBadge_[cab]);

    // Middle White Readout Box with Left Circular Ring + Right Timer/Price
    lv_obj_t* stBox = lv_obj_create(card);
    dryerStatusBox_[cab] = stBox;
    lv_obj_set_size(stBox, 210, 62);
    lv_obj_set_pos(stBox, 5, 33);
    lv_obj_set_style_radius(stBox, 10, 0);
    lv_obj_set_style_bg_color(stBox, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(stBox, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(stBox, 2, 0);
    lv_obj_set_style_border_color(stBox, lv_color_hex(stBoxBorders[cab]), 0);
    lv_obj_set_style_pad_all(stBox, 0, 0);
    lv_obj_clear_flag(stBox, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* ring = lv_obj_create(stBox);
    dryerIconRing_[cab] = ring;
    lv_obj_set_size(ring, 46, 46);
    lv_obj_set_pos(ring, 6, 6);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(ring, lv_color_hex(ringBgs[cab]), 0);
    lv_obj_set_style_bg_opa(ring, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ring, 3, 0);
    lv_obj_set_style_border_color(ring, lv_color_hex(cardBorders[cab]), 0);
    lv_obj_set_style_pad_all(ring, 0, 0);
    lv_obj_clear_flag(ring, LV_OBJ_FLAG_SCROLLABLE);

    dryerIconLabel_[cab] = lv_label_create(ring);
    lv_label_set_text(dryerIconLabel_[cab], "28m");
    lv_obj_set_style_text_font(dryerIconLabel_[cab], &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(dryerIconLabel_[cab], lv_color_hex(titleCols[cab]), 0);
    lv_obj_center(dryerIconLabel_[cab]);

    dryerTimerLabel_[cab] = lv_label_create(stBox);
    lv_label_set_text(dryerTimerLabel_[cab], "30,000");
    lv_obj_set_style_text_font(dryerTimerLabel_[cab], &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(dryerTimerLabel_[cab], lv_color_hex(titleCols[cab]), 0);
    lv_obj_set_width(dryerTimerLabel_[cab], 146);
    lv_obj_set_style_text_align(dryerTimerLabel_[cab], LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(dryerTimerLabel_[cab], 56, 2);

    dryerSubInfoLabel_[cab] = lv_label_create(stBox);
    lv_label_set_text(dryerSubInfoLabel_[cab], shapeLaoText("ກີບ (ອົບ 28 ນາທີ)").c_str());
    lv_obj_set_style_text_font(dryerSubInfoLabel_[cab], &notosanslao_shaped_20, 0);
    lv_obj_set_style_text_color(dryerSubInfoLabel_[cab], lv_color_hex(0x64748B), 0);
    lv_obj_set_width(dryerSubInfoLabel_[cab], 146);
    lv_obj_set_style_text_align(dryerSubInfoLabel_[cab], LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(dryerSubInfoLabel_[cab], 56, 33);

    // Bottom Strip inside Upper Card: either Ready/Cooldown Strip OR Stepper [-][xN][+]
    lv_obj_t* rStrip = lv_obj_create(card);
    dryerReadyStrip_[cab] = rStrip;
    lv_obj_set_size(rStrip, 210, 42);
    lv_obj_set_pos(rStrip, 5, 100);
    lv_obj_set_style_radius(rStrip, 9, 0);
    lv_obj_set_style_bg_color(rStrip, lv_color_hex(0xE8F5E9), 0);
    lv_obj_set_style_bg_opa(rStrip, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(rStrip, 1, 0);
    lv_obj_set_style_border_color(rStrip, lv_color_hex(0x81C784), 0);
    lv_obj_set_style_pad_all(rStrip, 0, 0);
    lv_obj_clear_flag(rStrip, LV_OBJ_FLAG_SCROLLABLE);

    dryerReadyLabel_[cab] = lv_label_create(rStrip);
    lv_label_set_text(dryerReadyLabel_[cab], shapeLaoText("ກົດປຸ່ມດ້ານລຸ່ມເພື່ອເລີ່ມອົບ").c_str());
    lv_obj_set_style_text_font(dryerReadyLabel_[cab], &notosanslao_shaped_20, 0);
    lv_obj_set_style_text_color(dryerReadyLabel_[cab], lv_color_hex(0x1B5E20), 0);
    lv_obj_center(dryerReadyLabel_[cab]);

    // Multiplier Stepper Row (shown when running & > 240s remaining)
    lv_obj_t* mRow = lv_obj_create(card);
    dryerMultRow_[cab] = mRow;
    lv_obj_set_size(mRow, 210, 42);
    lv_obj_set_pos(mRow, 5, 100);
    lv_obj_set_style_bg_opa(mRow, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(mRow, 0, 0);
    lv_obj_set_style_pad_all(mRow, 0, 0);
    lv_obj_clear_flag(mRow, LV_OBJ_FLAG_SCROLLABLE);

    dryerMultMinusBtn_[cab] = lv_btn_create(mRow);
    lv_obj_set_size(dryerMultMinusBtn_[cab], 46, 38);
    lv_obj_set_pos(dryerMultMinusBtn_[cab], 0, 2);
    lv_obj_set_style_radius(dryerMultMinusBtn_[cab], 8, 0);
    lv_obj_set_style_bg_color(dryerMultMinusBtn_[cab], lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_width(dryerMultMinusBtn_[cab], 2, 0);
    lv_obj_set_style_border_color(dryerMultMinusBtn_[cab], lv_color_hex(cardBorders[cab]), 0);
    lv_obj_add_event_cb(dryerMultMinusBtn_[cab], dryerMultMinusEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<uintptr_t>(cab)));
    lv_obj_t* mMinusLbl = lv_label_create(dryerMultMinusBtn_[cab]);
    lv_label_set_text(mMinusLbl, LV_SYMBOL_MINUS);
    lv_obj_set_style_text_font(mMinusLbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(mMinusLbl, lv_color_hex(titleCols[cab]), 0);
    lv_obj_center(mMinusLbl);

    lv_obj_t* mBox = lv_obj_create(mRow);
    lv_obj_set_size(mBox, 110, 38);
    lv_obj_set_pos(mBox, 50, 2);
    lv_obj_set_style_radius(mBox, 8, 0);
    lv_obj_set_style_bg_color(mBox, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_width(mBox, 2, 0);
    lv_obj_set_style_border_color(mBox, lv_color_hex(cardBorders[cab]), 0);
    lv_obj_set_style_pad_all(mBox, 0, 0);
    lv_obj_clear_flag(mBox, LV_OBJ_FLAG_SCROLLABLE);

    dryerMultLabel_[cab] = lv_label_create(mBox);
    lv_label_set_text(dryerMultLabel_[cab], "x1 (+5m)");
    lv_obj_set_style_text_font(dryerMultLabel_[cab], &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(dryerMultLabel_[cab], lv_color_hex(titleCols[cab]), 0);
    lv_obj_center(dryerMultLabel_[cab]);

    dryerMultPlusBtn_[cab] = lv_btn_create(mRow);
    lv_obj_set_size(dryerMultPlusBtn_[cab], 46, 38);
    lv_obj_set_pos(dryerMultPlusBtn_[cab], 164, 2);
    lv_obj_set_style_radius(dryerMultPlusBtn_[cab], 8, 0);
    lv_obj_set_style_bg_color(dryerMultPlusBtn_[cab], lv_color_hex(cardBorders[cab]), 0);
    lv_obj_add_event_cb(dryerMultPlusBtn_[cab], dryerMultPlusEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<uintptr_t>(cab)));
    lv_obj_t* mPlusLbl = lv_label_create(dryerMultPlusBtn_[cab]);
    lv_label_set_text(mPlusLbl, LV_SYMBOL_PLUS);
    lv_obj_set_style_text_font(mPlusLbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(mPlusLbl, lv_color_hex(badgeTxtCols[cab]), 0);
    lv_obj_center(mPlusLbl);

    lv_obj_add_flag(mRow, LV_OBJ_FLAG_HIDDEN);

    // 2. DETACHED GIANT 3D TACTILE PUSH-BUTTON AT BOTTOM (224 x 94 at y = 158)
    lv_obj_t* actShadow = lv_obj_create(dryerGroup_);
    dryerActionShadow_[cab] = actShadow;
    lv_obj_set_size(actShadow, 224, 92);
    lv_obj_set_pos(actShadow, xPos, 163);
    lv_obj_set_style_radius(actShadow, 16, 0);
    lv_obj_set_style_bg_color(actShadow, lv_color_hex(btn3dShadows[cab]), 0);
    lv_obj_set_style_bg_opa(actShadow, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(actShadow, 0, 0);
    lv_obj_clear_flag(actShadow, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(actShadow, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* actBtn = lv_btn_create(dryerGroup_);
    dryerActionBtn_[cab] = actBtn;
    lv_obj_set_size(actBtn, 224, 92);
    lv_obj_set_pos(actBtn, xPos, 157);
    lv_obj_set_style_radius(actBtn, 16, 0);
    lv_obj_set_style_bg_color(actBtn, lv_color_hex(btnTopCols[cab]), 0);
    lv_obj_set_style_bg_grad_color(actBtn, lv_color_hex(btnBotCols[cab]), 0);
    lv_obj_set_style_bg_grad_dir(actBtn, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(actBtn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(actBtn, 2, 0);
    lv_obj_set_style_border_color(actBtn, lv_color_hex(btnBorders[cab]), 0);
    lv_obj_set_style_pad_all(actBtn, 0, 0);
    lv_obj_set_style_translate_y(actBtn, 5, LV_STATE_PRESSED);
    lv_obj_add_event_cb(actBtn, dryerActionEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<uintptr_t>(cab)));

    dryerActionTitle_[cab] = lv_label_create(actBtn);
    lv_label_set_text(dryerActionTitle_[cab], shapeLaoText(cab == 0 ? "ກົດເລີ່ມອົບ ຕູ້ເທິງ #1" : "ກົດເລີ່ມອົບ ຕູ້ລຸ່ມ #2").c_str());
    lv_obj_set_style_text_font(dryerActionTitle_[cab], &notosanslao_shaped_20, 0);
    lv_obj_set_style_text_color(dryerActionTitle_[cab], lv_color_hex(btnTitleCols[cab]), 0);
    lv_obj_align(dryerActionTitle_[cab], LV_ALIGN_TOP_MID, 0, 6);

    // Crisp White Inner Price & Pay Ribbon inside the 3D Button
    lv_obj_t* pPill = lv_obj_create(actBtn);
    lv_obj_set_size(pPill, 208, 42);
    lv_obj_align(pPill, LV_ALIGN_BOTTOM_MID, 0, -7);
    lv_obj_set_style_radius(pPill, 10, 0);
    lv_obj_set_style_bg_color(pPill, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(pPill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(pPill, 0, 0);
    lv_obj_set_style_pad_all(pPill, 0, 0);
    lv_obj_clear_flag(pPill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(pPill, LV_OBJ_FLAG_CLICKABLE);

    dryerActionOrigPrice_[cab] = lv_label_create(pPill);
    lv_label_set_text(dryerActionOrigPrice_[cab], "");
    lv_obj_set_style_text_font(dryerActionOrigPrice_[cab], &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(dryerActionOrigPrice_[cab], lv_color_hex(0x64748B), 0);
    lv_obj_set_style_text_decor(dryerActionOrigPrice_[cab], LV_TEXT_DECOR_STRIKETHROUGH, 0);
    lv_obj_set_pos(dryerActionOrigPrice_[cab], 6, 3);
    lv_obj_add_flag(dryerActionOrigPrice_[cab], LV_OBJ_FLAG_HIDDEN);

    dryerPromoBadge_[cab] = lv_obj_create(pPill);
    lv_obj_set_size(dryerPromoBadge_[cab], 56, 17);
    lv_obj_set_pos(dryerPromoBadge_[cab], 58, 2);
    lv_obj_set_style_radius(dryerPromoBadge_[cab], 5, 0);
    lv_obj_set_style_bg_color(dryerPromoBadge_[cab], lv_color_hex(0xFACC15), 0);
    lv_obj_set_style_bg_opa(dryerPromoBadge_[cab], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(dryerPromoBadge_[cab], 0, 0);
    lv_obj_set_style_shadow_width(dryerPromoBadge_[cab], 0, 0);
    lv_obj_set_style_pad_all(dryerPromoBadge_[cab], 0, 0);
    lv_obj_clear_flag(dryerPromoBadge_[cab], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    dryerPromoBadgeLabel_[cab] = lv_label_create(dryerPromoBadge_[cab]);
    lv_label_set_text(dryerPromoBadgeLabel_[cab], "-20%");
    lv_obj_set_style_text_font(dryerPromoBadgeLabel_[cab], &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(dryerPromoBadgeLabel_[cab], lv_color_hex(0x0F172A), 0);
    lv_obj_center(dryerPromoBadgeLabel_[cab]);
    lv_obj_add_flag(dryerPromoBadge_[cab], LV_OBJ_FLAG_HIDDEN);

    dryerActionPrice_[cab] = lv_label_create(pPill);
    lv_label_set_text(dryerActionPrice_[cab], "30,000 LAK");
    lv_obj_set_style_text_font(dryerActionPrice_[cab], &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(dryerActionPrice_[cab], lv_color_hex(titleCols[cab]), 0);
    lv_obj_align(dryerActionPrice_[cab], LV_ALIGN_LEFT_MID, 10, 0);

    lv_obj_t* payBadge = lv_obj_create(pPill);
    dryerActionPayBadge_[cab] = payBadge;
    lv_obj_set_size(payBadge, 86, 30);
    lv_obj_align(payBadge, LV_ALIGN_RIGHT_MID, -6, 0);
    lv_obj_set_style_radius(payBadge, 7, 0);
    lv_obj_set_style_bg_color(payBadge, lv_color_hex(cardBorders[cab]), 0);
    lv_obj_set_style_bg_opa(payBadge, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(payBadge, 0, 0);
    lv_obj_set_style_pad_all(payBadge, 0, 0);
    lv_obj_clear_flag(payBadge, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(payBadge, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* payLbl = lv_label_create(payBadge);
    lv_label_set_text(payLbl, shapeLaoText("ຈ່າຍເງິນ").c_str());
    lv_obj_set_style_text_font(payLbl, &notosanslao_shaped_20, 0);
    lv_obj_set_style_text_color(payLbl, lv_color_hex(badgeTxtCols[cab]), 0);
    lv_obj_center(payLbl);

    refreshDryerCabinetUi(cab, true);
  }
}

void WasherView::buildSingleDryerGroup() {
  singleDryerGroup_ = lv_obj_create(select_.native());
  lv_obj_set_size(singleDryerGroup_, 480, 258);
  lv_obj_set_pos(singleDryerGroup_, 0, 60);
  lv_obj_set_style_bg_opa(singleDryerGroup_, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(singleDryerGroup_, 0, 0);
  lv_obj_set_style_pad_all(singleDryerGroup_, 0, 0);
  lv_obj_clear_flag(singleDryerGroup_, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(singleDryerGroup_, LV_OBJ_FLAG_HIDDEN);

  // 1. SPACIOUS 1-CABINET CENTERED CARD (464x148 at x=8, y=2)
  singleDryerCard_ = lv_obj_create(singleDryerGroup_);
  lv_obj_set_size(singleDryerCard_, 464, 148);
  lv_obj_set_pos(singleDryerCard_, 8, 2);
  lv_obj_set_style_radius(singleDryerCard_, 14, 0);
  lv_obj_set_style_bg_color(singleDryerCard_, lv_color_hex(0xFFF3EC), 0);
  lv_obj_set_style_bg_opa(singleDryerCard_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(singleDryerCard_, 2, 0);
  lv_obj_set_style_border_color(singleDryerCard_, lv_color_hex(0xD32F2F), 0);
  lv_obj_set_style_shadow_width(singleDryerCard_, 10, 0);
  lv_obj_set_style_shadow_opa(singleDryerCard_, LV_OPA_20, 0);
  lv_obj_set_style_shadow_color(singleDryerCard_, lv_color_hex(0x0B2239), 0);
  lv_obj_set_style_pad_all(singleDryerCard_, 0, 0);
  lv_obj_clear_flag(singleDryerCard_, LV_OBJ_FLAG_SCROLLABLE);

  // Top Header inside Card: [#dryerNo[0]] + [ເຄື່ອງອົບດ່ຽວ] + [Status Pill]
  singleDryerNumBadge_ = lv_obj_create(singleDryerCard_);
  lv_obj_set_size(singleDryerNumBadge_, 48, 26);
  lv_obj_set_pos(singleDryerNumBadge_, 10, 6);
  lv_obj_set_style_radius(singleDryerNumBadge_, 8, 0);
  lv_obj_set_style_bg_color(singleDryerNumBadge_, lv_color_hex(0xD32F2F), 0);
  lv_obj_set_style_bg_opa(singleDryerNumBadge_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(singleDryerNumBadge_, 0, 0);
  lv_obj_set_style_pad_all(singleDryerNumBadge_, 0, 0);
  lv_obj_clear_flag(singleDryerNumBadge_, LV_OBJ_FLAG_SCROLLABLE);

  singleDryerNumLabel_ = lv_label_create(singleDryerNumBadge_);
  String initNo = "#" + ((settings_ && !settings_->dryerNo[0].isEmpty()) ? settings_->dryerNo[0] : String("1"));
  lv_label_set_text(singleDryerNumLabel_, initNo.c_str());
  lv_obj_set_style_text_font(singleDryerNumLabel_, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(singleDryerNumLabel_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_center(singleDryerNumLabel_);

  lv_obj_t* sdTitle = lv_label_create(singleDryerCard_);
  lv_label_set_text(sdTitle, shapeLaoText("ເຄື່ອງອົບດ່ຽວ").c_str());
  lv_obj_set_style_text_font(sdTitle, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(sdTitle, lv_color_hex(0xB71C1C), 0);
  lv_obj_set_pos(sdTitle, 66, 7);

  singleDryerStatusPill_ = lv_obj_create(singleDryerCard_);
  lv_obj_set_size(singleDryerStatusPill_, 110, 26);
  lv_obj_set_pos(singleDryerStatusPill_, 342, 6);
  lv_obj_set_style_radius(singleDryerStatusPill_, 13, 0);
  lv_obj_set_style_bg_color(singleDryerStatusPill_, lv_color_hex(0x2E7D32), 0);
  lv_obj_set_style_bg_opa(singleDryerStatusPill_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(singleDryerStatusPill_, 0, 0);
  lv_obj_set_style_pad_all(singleDryerStatusPill_, 0, 0);
  lv_obj_clear_flag(singleDryerStatusPill_, LV_OBJ_FLAG_SCROLLABLE);

  singleDryerStatusLabel_ = lv_label_create(singleDryerStatusPill_);
  lv_label_set_text(singleDryerStatusLabel_, shapeLaoText("ວ່າງ").c_str());
  lv_obj_set_style_text_font(singleDryerStatusLabel_, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(singleDryerStatusLabel_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_center(singleDryerStatusLabel_);

  // Middle White Readout Box (444x64 at x=8, y=38)
  singleDryerReadoutBox_ = lv_obj_create(singleDryerCard_);
  lv_obj_set_size(singleDryerReadoutBox_, 444, 64);
  lv_obj_set_pos(singleDryerReadoutBox_, 8, 38);
  lv_obj_set_style_radius(singleDryerReadoutBox_, 10, 0);
  lv_obj_set_style_bg_color(singleDryerReadoutBox_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_bg_opa(singleDryerReadoutBox_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(singleDryerReadoutBox_, 2, 0);
  lv_obj_set_style_border_color(singleDryerReadoutBox_, lv_color_hex(0xFFCDD2), 0);
  lv_obj_set_style_pad_all(singleDryerReadoutBox_, 0, 0);
  lv_obj_clear_flag(singleDryerReadoutBox_, LV_OBJ_FLAG_SCROLLABLE);

  singleDryerIconRing_ = lv_obj_create(singleDryerReadoutBox_);
  lv_obj_set_size(singleDryerIconRing_, 50, 50);
  lv_obj_set_pos(singleDryerIconRing_, 10, 5);
  lv_obj_set_style_radius(singleDryerIconRing_, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(singleDryerIconRing_, lv_color_hex(0xFFEBEE), 0);
  lv_obj_set_style_bg_opa(singleDryerIconRing_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(singleDryerIconRing_, 3, 0);
  lv_obj_set_style_border_color(singleDryerIconRing_, lv_color_hex(0xD32F2F), 0);
  lv_obj_set_style_pad_all(singleDryerIconRing_, 0, 0);
  lv_obj_clear_flag(singleDryerIconRing_, LV_OBJ_FLAG_SCROLLABLE);

  singleDryerIconLabel_ = lv_label_create(singleDryerIconRing_);
  lv_label_set_text(singleDryerIconLabel_, "28m");
  lv_obj_set_style_text_font(singleDryerIconLabel_, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(singleDryerIconLabel_, lv_color_hex(0xB71C1C), 0);
  lv_obj_center(singleDryerIconLabel_);

  singleDryerMainLabel_ = lv_label_create(singleDryerReadoutBox_);
  lv_label_set_text(singleDryerMainLabel_, "30,000");
  lv_obj_set_style_text_font(singleDryerMainLabel_, &lv_font_montserrat_36, 0);
  lv_obj_set_style_text_color(singleDryerMainLabel_, lv_color_hex(0xB71C1C), 0);
  lv_obj_set_width(singleDryerMainLabel_, 350);
  lv_obj_set_style_text_align(singleDryerMainLabel_, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_pos(singleDryerMainLabel_, 70, 0);

  singleDryerSubLabel_ = lv_label_create(singleDryerReadoutBox_);
  lv_label_set_text(singleDryerSubLabel_, shapeLaoText("ກີບ (ອົບ 28 ນາທີ)").c_str());
  lv_obj_set_style_text_font(singleDryerSubLabel_, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(singleDryerSubLabel_, lv_color_hex(0x64748B), 0);
  lv_obj_set_width(singleDryerSubLabel_, 350);
  lv_obj_set_style_text_align(singleDryerSubLabel_, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_pos(singleDryerSubLabel_, 70, 36);

  singleDryerPromoBadge_ = lv_obj_create(singleDryerReadoutBox_);
  lv_obj_set_size(singleDryerPromoBadge_, 78, 22);
  lv_obj_set_pos(singleDryerPromoBadge_, 346, 6);
  lv_obj_set_style_radius(singleDryerPromoBadge_, 6, 0);
  lv_obj_set_style_bg_color(singleDryerPromoBadge_, lv_color_hex(0xFACC15), 0);
  lv_obj_set_style_bg_opa(singleDryerPromoBadge_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(singleDryerPromoBadge_, 0, 0);
  lv_obj_set_style_shadow_width(singleDryerPromoBadge_, 0, 0);
  lv_obj_set_style_pad_all(singleDryerPromoBadge_, 0, 0);
  lv_obj_clear_flag(singleDryerPromoBadge_, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  singleDryerPromoBadgeLabel_ = lv_label_create(singleDryerPromoBadge_);
  lv_label_set_text(singleDryerPromoBadgeLabel_, "-20%");
  lv_obj_set_style_text_font(singleDryerPromoBadgeLabel_, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(singleDryerPromoBadgeLabel_, lv_color_hex(0x0F172A), 0);
  lv_obj_center(singleDryerPromoBadgeLabel_);
  lv_obj_add_flag(singleDryerPromoBadge_, LV_OBJ_FLAG_HIDDEN);

  singleDryerOrigPriceLabel_ = lv_label_create(singleDryerReadoutBox_);
  lv_label_set_text(singleDryerOrigPriceLabel_, "");
  lv_obj_set_style_text_font(singleDryerOrigPriceLabel_, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(singleDryerOrigPriceLabel_, lv_color_hex(0x64748B), 0);
  lv_obj_set_style_text_decor(singleDryerOrigPriceLabel_, LV_TEXT_DECOR_STRIKETHROUGH, 0);
  lv_obj_set_width(singleDryerOrigPriceLabel_, 126);
  lv_obj_set_style_text_align(singleDryerOrigPriceLabel_, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_pos(singleDryerOrigPriceLabel_, 310, 35);
  lv_obj_add_flag(singleDryerOrigPriceLabel_, LV_OBJ_FLAG_HIDDEN);

  // Bottom Ready / Cool-Down Strip inside Card (444x34 at x=8, y=106)
  singleDryerReadyStrip_ = lv_obj_create(singleDryerCard_);
  lv_obj_set_size(singleDryerReadyStrip_, 444, 34);
  lv_obj_set_pos(singleDryerReadyStrip_, 8, 106);
  lv_obj_set_style_radius(singleDryerReadyStrip_, 8, 0);
  lv_obj_set_style_bg_color(singleDryerReadyStrip_, lv_color_hex(0xE8F5E9), 0);
  lv_obj_set_style_bg_opa(singleDryerReadyStrip_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(singleDryerReadyStrip_, 1, 0);
  lv_obj_set_style_border_color(singleDryerReadyStrip_, lv_color_hex(0x81C784), 0);
  lv_obj_set_style_pad_all(singleDryerReadyStrip_, 0, 0);
  lv_obj_clear_flag(singleDryerReadyStrip_, LV_OBJ_FLAG_SCROLLABLE);

  singleDryerReadyLabel_ = lv_label_create(singleDryerReadyStrip_);
  lv_label_set_text(singleDryerReadyLabel_, shapeLaoText("ກົດປຸ່ມດ້ານລຸ່ມເພື່ອເລີ່ມອົບ").c_str());
  lv_obj_set_style_text_font(singleDryerReadyLabel_, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(singleDryerReadyLabel_, lv_color_hex(0x1B5E20), 0);
  lv_obj_center(singleDryerReadyLabel_);

  // Bottom Multiplier Stepper Row (shown when running & rem > 240s)
  singleDryerMultRow_ = lv_obj_create(singleDryerCard_);
  lv_obj_set_size(singleDryerMultRow_, 444, 34);
  lv_obj_set_pos(singleDryerMultRow_, 8, 106);
  lv_obj_set_style_bg_opa(singleDryerMultRow_, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(singleDryerMultRow_, 0, 0);
  lv_obj_set_style_pad_all(singleDryerMultRow_, 0, 0);
  lv_obj_clear_flag(singleDryerMultRow_, LV_OBJ_FLAG_SCROLLABLE);

  singleDryerMultMinusBtn_ = lv_btn_create(singleDryerMultRow_);
  lv_obj_set_size(singleDryerMultMinusBtn_, 86, 32);
  lv_obj_set_pos(singleDryerMultMinusBtn_, 0, 1);
  lv_obj_set_style_radius(singleDryerMultMinusBtn_, 8, 0);
  lv_obj_set_style_bg_color(singleDryerMultMinusBtn_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_border_width(singleDryerMultMinusBtn_, 2, 0);
  lv_obj_set_style_border_color(singleDryerMultMinusBtn_, lv_color_hex(0xD32F2F), 0);
  lv_obj_add_event_cb(singleDryerMultMinusBtn_, singleDryerMultEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<intptr_t>(-1)));
  lv_obj_t* sdMinLbl = lv_label_create(singleDryerMultMinusBtn_);
  lv_label_set_text(sdMinLbl, LV_SYMBOL_MINUS);
  lv_obj_set_style_text_font(sdMinLbl, &lv_font_montserrat_20, 0);
  lv_obj_set_style_text_color(sdMinLbl, lv_color_hex(0xB71C1C), 0);
  lv_obj_center(sdMinLbl);

  lv_obj_t* sdMBox = lv_obj_create(singleDryerMultRow_);
  lv_obj_set_size(sdMBox, 256, 32);
  lv_obj_set_pos(sdMBox, 94, 1);
  lv_obj_set_style_radius(sdMBox, 8, 0);
  lv_obj_set_style_bg_color(sdMBox, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_border_width(sdMBox, 2, 0);
  lv_obj_set_style_border_color(sdMBox, lv_color_hex(0xD32F2F), 0);
  lv_obj_set_style_pad_all(sdMBox, 0, 0);
  lv_obj_clear_flag(sdMBox, LV_OBJ_FLAG_SCROLLABLE);

  singleDryerMultLabel_ = lv_label_create(sdMBox);
  lv_label_set_text(singleDryerMultLabel_, "x1 (+5m)");
  lv_obj_set_style_text_font(singleDryerMultLabel_, &lv_font_montserrat_20, 0);
  lv_obj_set_style_text_color(singleDryerMultLabel_, lv_color_hex(0xB71C1C), 0);
  lv_obj_center(singleDryerMultLabel_);

  singleDryerMultPlusBtn_ = lv_btn_create(singleDryerMultRow_);
  lv_obj_set_size(singleDryerMultPlusBtn_, 86, 32);
  lv_obj_set_pos(singleDryerMultPlusBtn_, 358, 1);
  lv_obj_set_style_radius(singleDryerMultPlusBtn_, 8, 0);
  lv_obj_set_style_bg_color(singleDryerMultPlusBtn_, lv_color_hex(0xD32F2F), 0);
  lv_obj_add_event_cb(singleDryerMultPlusBtn_, singleDryerMultEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<intptr_t>(+1)));
  lv_obj_t* sdPlusLbl = lv_label_create(singleDryerMultPlusBtn_);
  lv_label_set_text(sdPlusLbl, LV_SYMBOL_PLUS);
  lv_obj_set_style_text_font(sdPlusLbl, &lv_font_montserrat_20, 0);
  lv_obj_set_style_text_color(sdPlusLbl, lv_color_hex(0xFFFFFF), 0);
  lv_obj_center(sdPlusLbl);
  lv_obj_add_flag(singleDryerMultRow_, LV_OBJ_FLAG_HIDDEN);

  // 2. DETACHED GIANT 3D CTA BUTTON (464x92 at x=8, y=156)
  singleDryerActionShadow_ = lv_obj_create(singleDryerGroup_);
  lv_obj_set_size(singleDryerActionShadow_, 464, 92);
  lv_obj_set_pos(singleDryerActionShadow_, 8, 162);
  lv_obj_set_style_radius(singleDryerActionShadow_, 16, 0);
  lv_obj_set_style_bg_color(singleDryerActionShadow_, lv_color_hex(0x7F0000), 0);
  lv_obj_set_style_bg_opa(singleDryerActionShadow_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(singleDryerActionShadow_, 0, 0);
  lv_obj_clear_flag(singleDryerActionShadow_, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

  singleDryerActionBtn_ = lv_btn_create(singleDryerGroup_);
  lv_obj_set_size(singleDryerActionBtn_, 464, 92);
  lv_obj_set_pos(singleDryerActionBtn_, 8, 156);
  lv_obj_set_style_radius(singleDryerActionBtn_, 16, 0);
  lv_obj_set_style_bg_color(singleDryerActionBtn_, lv_color_hex(0xEF5350), 0);
  lv_obj_set_style_bg_grad_color(singleDryerActionBtn_, lv_color_hex(0xD32F2F), 0);
  lv_obj_set_style_bg_grad_dir(singleDryerActionBtn_, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_bg_opa(singleDryerActionBtn_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(singleDryerActionBtn_, 2, 0);
  lv_obj_set_style_border_color(singleDryerActionBtn_, lv_color_hex(0xFFCDD2), 0);
  lv_obj_set_style_pad_all(singleDryerActionBtn_, 0, 0);
  lv_obj_set_style_translate_y(singleDryerActionBtn_, 5, LV_STATE_PRESSED);
  lv_obj_add_event_cb(singleDryerActionBtn_, singleDryerActionEvent, LV_EVENT_CLICKED, nullptr);

  singleDryerActionTitle_ = lv_label_create(singleDryerActionBtn_);
  lv_label_set_text(singleDryerActionTitle_, shapeLaoText("ກົດເລີ່ມອົບ ເຄື່ອງອົບດ່ຽວ #1").c_str());
  lv_obj_set_style_text_font(singleDryerActionTitle_, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(singleDryerActionTitle_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_align(singleDryerActionTitle_, LV_ALIGN_TOP_MID, 0, 7);

  lv_obj_t* sdPill = lv_obj_create(singleDryerActionBtn_);
  lv_obj_set_size(sdPill, 444, 42);
  lv_obj_align(sdPill, LV_ALIGN_BOTTOM_MID, 0, -7);
  lv_obj_set_style_radius(sdPill, 10, 0);
  lv_obj_set_style_bg_color(sdPill, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_bg_opa(sdPill, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(sdPill, 0, 0);
  lv_obj_set_style_pad_all(sdPill, 0, 0);
  lv_obj_clear_flag(sdPill, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

  singleDryerActionPrice_ = lv_label_create(sdPill);
  lv_label_set_text(singleDryerActionPrice_, "30,000 LAK");
  lv_obj_set_style_text_font(singleDryerActionPrice_, &lv_font_montserrat_20, 0);
  lv_obj_set_style_text_color(singleDryerActionPrice_, lv_color_hex(0xB71C1C), 0);
  lv_obj_align(singleDryerActionPrice_, LV_ALIGN_LEFT_MID, 14, 0);

  singleDryerActionOrigPrice_ = lv_label_create(sdPill);
  lv_label_set_text(singleDryerActionOrigPrice_, "");
  lv_obj_set_style_text_font(singleDryerActionOrigPrice_, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(singleDryerActionOrigPrice_, lv_color_hex(0x64748B), 0);
  lv_obj_set_style_text_decor(singleDryerActionOrigPrice_, LV_TEXT_DECOR_STRIKETHROUGH, 0);
  lv_obj_align(singleDryerActionOrigPrice_, LV_ALIGN_LEFT_MID, 174, 0);
  lv_obj_add_flag(singleDryerActionOrigPrice_, LV_OBJ_FLAG_HIDDEN);

  singleDryerActionPayBadge_ = lv_obj_create(sdPill);
  lv_obj_set_size(singleDryerActionPayBadge_, 118, 30);
  lv_obj_align(singleDryerActionPayBadge_, LV_ALIGN_RIGHT_MID, -8, 0);
  lv_obj_set_style_radius(singleDryerActionPayBadge_, 8, 0);
  lv_obj_set_style_bg_color(singleDryerActionPayBadge_, lv_color_hex(0xD32F2F), 0);
  lv_obj_set_style_bg_opa(singleDryerActionPayBadge_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(singleDryerActionPayBadge_, 0, 0);
  lv_obj_set_style_pad_all(singleDryerActionPayBadge_, 0, 0);
  lv_obj_clear_flag(singleDryerActionPayBadge_, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

  lv_obj_t* sdPayLbl = lv_label_create(singleDryerActionPayBadge_);
  lv_label_set_text(sdPayLbl, shapeLaoText("ຈ່າຍເງິນ").c_str());
  lv_obj_set_style_text_font(sdPayLbl, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(sdPayLbl, lv_color_hex(0xFFFFFF), 0);
  lv_obj_center(sdPayLbl);

  refreshSingleDryerUi(true);
}

void WasherView::buildVendingGroup() {
  vendingGroup_ = lv_obj_create(select_.native());
  lv_obj_set_size(vendingGroup_, 480, 258);
  lv_obj_set_pos(vendingGroup_, 0, 60);
  lv_obj_set_style_bg_opa(vendingGroup_, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(vendingGroup_, 0, 0);
  lv_obj_set_style_pad_all(vendingGroup_, 0, 0);
  lv_obj_clear_flag(vendingGroup_, LV_OBJ_FLAG_SCROLLABLE);

  // =====================================================================
  // LEFT COLUMN (x = 8, w = 224): Hero Amount Card + [- ຫຼຸດ] / [+ ເພີ່ມ]
  // (Matches 4.3" Vending Layout in ui_ScreenAmount.c)
  // =====================================================================
  vendingCard_ = lv_obj_create(vendingGroup_);
  lv_obj_set_size(vendingCard_, 224, 134);
  lv_obj_set_pos(vendingCard_, 8, 2);
  lv_obj_set_style_radius(vendingCard_, 14, 0);
  lv_obj_set_style_bg_color(vendingCard_, lv_color_hex(0x102242), 0);
  lv_obj_set_style_bg_grad_color(vendingCard_, lv_color_hex(0x081224), 0);
  lv_obj_set_style_bg_grad_dir(vendingCard_, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_bg_opa(vendingCard_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(vendingCard_, 2, 0);
  lv_obj_set_style_border_color(vendingCard_, lv_color_hex(0x38BDF8), 0);
  lv_obj_set_style_pad_all(vendingCard_, 0, 0);
  lv_obj_clear_flag(vendingCard_, LV_OBJ_FLAG_SCROLLABLE);

  // Top-left subtitle inside Hero Card
  lv_obj_t* amtTitle = lv_label_create(vendingCard_);
  lv_label_set_text(amtTitle, shapeLaoText("ຍອດເງິນຊຳລະ").c_str());
  lv_obj_set_style_text_font(amtTitle, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(amtTitle, lv_color_hex(0x93C5FD), 0);
  lv_obj_align(amtTitle, LV_ALIGN_TOP_LEFT, 8, 6);

  // Top-right Reset button ("ຣີເຊັດ")
  lv_obj_t* btnReset = lv_btn_create(vendingCard_);
  lv_obj_set_size(btnReset, 64, 26);
  lv_obj_align(btnReset, LV_ALIGN_TOP_RIGHT, -6, 6);
  lv_obj_set_style_radius(btnReset, 7, 0);
  lv_obj_set_style_bg_color(btnReset, lv_color_hex(0x291D14), 0);
  lv_obj_set_style_bg_grad_color(btnReset, lv_color_hex(0x17100B), 0);
  lv_obj_set_style_bg_grad_dir(btnReset, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_bg_color(btnReset, lv_color_hex(0xD97706), LV_STATE_PRESSED);
  lv_obj_set_style_border_width(btnReset, 1, 0);
  lv_obj_set_style_border_color(btnReset, lv_color_hex(0xF59E0B), 0);
  lv_obj_set_style_pad_all(btnReset, 0, 0);
  lv_obj_add_event_cb(btnReset, vendingResetEvent, LV_EVENT_CLICKED, nullptr);

  lv_obj_t* rstLbl = lv_label_create(btnReset);
  lv_label_set_text(rstLbl, shapeLaoText("ຣີເຊັດ").c_str());
  lv_obj_set_style_text_font(rstLbl, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(rstLbl, lv_color_hex(0xFDE68A), 0);
  lv_obj_center(rstLbl);

  // Inner recessed dark display well for numeric amount
  vendingAmountBox_ = lv_obj_create(vendingCard_);
  lv_obj_set_size(vendingAmountBox_, 208, 86);
  lv_obj_set_pos(vendingAmountBox_, 6, 38);
  lv_obj_set_style_radius(vendingAmountBox_, 10, 0);
  lv_obj_set_style_bg_color(vendingAmountBox_, lv_color_hex(0x050A14), 0);
  lv_obj_set_style_bg_grad_color(vendingAmountBox_, lv_color_hex(0x070E1C), 0);
  lv_obj_set_style_bg_grad_dir(vendingAmountBox_, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_bg_opa(vendingAmountBox_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(vendingAmountBox_, 2, 0);
  lv_obj_set_style_border_color(vendingAmountBox_, lv_color_hex(0x1E3A6D), 0);
  lv_obj_set_style_pad_all(vendingAmountBox_, 0, 0);
  lv_obj_clear_flag(vendingAmountBox_, LV_OBJ_FLAG_SCROLLABLE);

  vendingAmountLabel_ = lv_label_create(vendingAmountBox_);
  lv_label_set_text(vendingAmountLabel_, "10,000");
  lv_obj_set_style_text_font(vendingAmountLabel_, &lv_font_montserrat_28, 0);
  lv_obj_set_style_text_color(vendingAmountLabel_, lv_color_hex(0xFACC15), 0);
  lv_obj_align(vendingAmountLabel_, LV_ALIGN_CENTER, 0, -10);

  lv_obj_t* unitLbl = lv_label_create(vendingAmountBox_);
  vendingUnitLabel_ = unitLbl;
  lv_label_set_text(unitLbl, shapeLaoText("ກີບ (LAK)").c_str());
  lv_obj_set_style_text_font(unitLbl, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(unitLbl, lv_color_hex(0x38BDF8), 0);
  lv_obj_align(unitLbl, LV_ALIGN_BOTTOM_MID, 0, -3);

  // Live Discounted Payable Preview Bar inside Vending Hero Box (shown when promo discounts vendingAmount_)
  vendingPromoPayBox_ = lv_obj_create(vendingAmountBox_);
  lv_obj_set_size(vendingPromoPayBox_, 196, 34);
  lv_obj_align(vendingPromoPayBox_, LV_ALIGN_BOTTOM_MID, 0, -4);
  lv_obj_set_style_radius(vendingPromoPayBox_, 8, 0);
  lv_obj_set_style_bg_color(vendingPromoPayBox_, lv_color_hex(0x1D4ED8), 0);
  lv_obj_set_style_bg_opa(vendingPromoPayBox_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(vendingPromoPayBox_, 1, 0);
  lv_obj_set_style_border_color(vendingPromoPayBox_, lv_color_hex(0x93C5FD), 0);
  lv_obj_set_style_shadow_width(vendingPromoPayBox_, 0, 0);
  lv_obj_set_style_pad_all(vendingPromoPayBox_, 0, 0);
  lv_obj_clear_flag(vendingPromoPayBox_, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

  vendingPromoBadge_ = lv_obj_create(vendingPromoPayBox_);
  lv_obj_set_size(vendingPromoBadge_, 58, 22);
  lv_obj_align(vendingPromoBadge_, LV_ALIGN_LEFT_MID, 4, 0);
  lv_obj_set_style_radius(vendingPromoBadge_, 5, 0);
  lv_obj_set_style_bg_color(vendingPromoBadge_, lv_color_hex(0xFACC15), 0);
  lv_obj_set_style_bg_opa(vendingPromoBadge_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(vendingPromoBadge_, 0, 0);
  lv_obj_set_style_pad_all(vendingPromoBadge_, 0, 0);
  lv_obj_clear_flag(vendingPromoBadge_, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

  vendingPromoBadgeLabel_ = lv_label_create(vendingPromoBadge_);
  lv_label_set_text(vendingPromoBadgeLabel_, "-20%");
  lv_obj_set_style_text_font(vendingPromoBadgeLabel_, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(vendingPromoBadgeLabel_, lv_color_hex(0x0F172A), 0);
  lv_obj_center(vendingPromoBadgeLabel_);

  vendingPromoPayLabel_ = lv_label_create(vendingPromoPayBox_);
  lv_label_set_text(vendingPromoPayLabel_, "");
  lv_obj_set_width(vendingPromoPayLabel_, 126);
  lv_obj_set_style_text_align(vendingPromoPayLabel_, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_font(vendingPromoPayLabel_, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(vendingPromoPayLabel_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_align(vendingPromoPayLabel_, LV_ALIGN_LEFT_MID, 64, 0);
  lv_obj_add_flag(vendingPromoPayBox_, LV_OBJ_FLAG_HIDDEN);

  // Stepper Pair Below Hero Card: [- ຫຼຸດ] (left) and [+ ເພີ່ມ] (right)
  vendingMinusBtn_ = lv_btn_create(vendingGroup_);
  lv_obj_set_size(vendingMinusBtn_, 108, 54);
  lv_obj_set_pos(vendingMinusBtn_, 8, 142);
  lv_obj_set_style_radius(vendingMinusBtn_, 12, 0);
  lv_obj_set_style_bg_color(vendingMinusBtn_, lv_color_hex(0xBE123C), 0);
  lv_obj_set_style_bg_grad_color(vendingMinusBtn_, lv_color_hex(0x881337), 0);
  lv_obj_set_style_bg_grad_dir(vendingMinusBtn_, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_bg_color(vendingMinusBtn_, lv_color_hex(0xE11D48), LV_STATE_PRESSED);
  lv_obj_set_style_border_width(vendingMinusBtn_, 2, 0);
  lv_obj_set_style_border_color(vendingMinusBtn_, lv_color_hex(0xFB7185), 0);
  lv_obj_set_style_pad_all(vendingMinusBtn_, 0, 0);
  lv_obj_add_event_cb(vendingMinusBtn_, vendingStepEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<intptr_t>(-1)));

  lv_obj_t* mBadge = lv_obj_create(vendingMinusBtn_);
  lv_obj_set_size(mBadge, 28, 28);
  lv_obj_align(mBadge, LV_ALIGN_LEFT_MID, 8, 0);
  lv_obj_set_style_radius(mBadge, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(mBadge, lv_color_hex(0x881337), 0);
  lv_obj_set_style_border_width(mBadge, 1, 0);
  lv_obj_set_style_border_color(mBadge, lv_color_hex(0xFDA4AF), 0);
  lv_obj_clear_flag(mBadge, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  lv_obj_t* vMinIcon = lv_label_create(mBadge);
  lv_label_set_text(vMinIcon, LV_SYMBOL_MINUS);
  lv_obj_set_style_text_font(vMinIcon, &lv_font_montserrat_20, 0);
  lv_obj_set_style_text_color(vMinIcon, lv_color_hex(0xFFFFFF), 0);
  lv_obj_center(vMinIcon);

  lv_obj_t* vMinTxt = lv_label_create(vendingMinusBtn_);
  lv_label_set_text(vMinTxt, shapeLaoText("ຫຼຸດ").c_str());
  lv_obj_set_style_text_font(vMinTxt, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(vMinTxt, lv_color_hex(0xFFFFFF), 0);
  lv_obj_align(vMinTxt, LV_ALIGN_LEFT_MID, 44, 0);

  vendingPlusBtn_ = lv_btn_create(vendingGroup_);
  lv_obj_set_size(vendingPlusBtn_, 108, 54);
  lv_obj_set_pos(vendingPlusBtn_, 124, 142);
  lv_obj_set_style_radius(vendingPlusBtn_, 12, 0);
  lv_obj_set_style_bg_color(vendingPlusBtn_, lv_color_hex(0x059669), 0);
  lv_obj_set_style_bg_grad_color(vendingPlusBtn_, lv_color_hex(0x065F46), 0);
  lv_obj_set_style_bg_grad_dir(vendingPlusBtn_, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_bg_color(vendingPlusBtn_, lv_color_hex(0x10B981), LV_STATE_PRESSED);
  lv_obj_set_style_border_width(vendingPlusBtn_, 2, 0);
  lv_obj_set_style_border_color(vendingPlusBtn_, lv_color_hex(0x34D399), 0);
  lv_obj_set_style_pad_all(vendingPlusBtn_, 0, 0);
  lv_obj_add_event_cb(vendingPlusBtn_, vendingStepEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<intptr_t>(+1)));

  lv_obj_t* pBadge = lv_obj_create(vendingPlusBtn_);
  lv_obj_set_size(pBadge, 28, 28);
  lv_obj_align(pBadge, LV_ALIGN_LEFT_MID, 8, 0);
  lv_obj_set_style_radius(pBadge, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(pBadge, lv_color_hex(0x064E3B), 0);
  lv_obj_set_style_border_width(pBadge, 1, 0);
  lv_obj_set_style_border_color(pBadge, lv_color_hex(0x6EE7B7), 0);
  lv_obj_clear_flag(pBadge, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  lv_obj_t* vPlusIcon = lv_label_create(pBadge);
  lv_label_set_text(vPlusIcon, LV_SYMBOL_PLUS);
  lv_obj_set_style_text_font(vPlusIcon, &lv_font_montserrat_20, 0);
  lv_obj_set_style_text_color(vPlusIcon, lv_color_hex(0xFFFFFF), 0);
  lv_obj_center(vPlusIcon);

  lv_obj_t* vPlusTxt = lv_label_create(vendingPlusBtn_);
  lv_label_set_text(vPlusTxt, shapeLaoText("ເພີ່ມ").c_str());
  lv_obj_set_style_text_font(vPlusTxt, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(vPlusTxt, lv_color_hex(0xFFFFFF), 0);
  lv_obj_align(vPlusTxt, LV_ALIGN_LEFT_MID, 44, 0);

  // =====================================================================
  // RIGHT COLUMN (x = 240, w = 232): 2x3 Grid of 6 Quick-Select Buttons
  // =====================================================================
  const char* presetTexts[6] = {"1,000", "2,000", "3,000", "5,000", "10,000", "20,000"};
  for (uint8_t i = 0; i < 6; ++i) {
    const int col = i % 2;
    const int row = i / 2;
    const int gx = 240 + col * 120;
    const int gy = 2 + row * 66;

    lv_obj_t* qb = lv_btn_create(vendingGroup_);
    vendingPresetBtns_[i] = qb;
    lv_obj_set_size(qb, 112, 62);
    lv_obj_set_pos(qb, gx, gy);
    lv_obj_set_style_radius(qb, 12, 0);
    lv_obj_set_style_bg_color(qb, lv_color_hex(0x162642), 0);
    lv_obj_set_style_bg_grad_color(qb, lv_color_hex(0x0D1729), 0);
    lv_obj_set_style_bg_grad_dir(qb, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_color(qb, lv_color_hex(0x0284C7), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(qb, 2, 0);
    lv_obj_set_style_border_color(qb, lv_color_hex(0x2B4C7E), 0);
    lv_obj_set_style_border_color(qb, lv_color_hex(0x7DD3FC), LV_STATE_PRESSED);
    lv_obj_set_style_pad_all(qb, 0, 0);
    lv_obj_add_event_cb(qb, vendingPresetEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<uintptr_t>(i)));

    // Top cyan accent bar
    lv_obj_t* qAcc = lv_obj_create(qb);
    lv_obj_set_size(qAcc, 48, 3);
    lv_obj_align(qAcc, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_radius(qAcc, 2, 0);
    lv_obj_set_style_bg_color(qAcc, lv_color_hex(0x38BDF8), 0);
    lv_obj_set_style_border_width(qAcc, 0, 0);
    lv_obj_clear_flag(qAcc, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* pLbl = lv_label_create(qb);
    vendingPresetLabels_[i] = pLbl;
    lv_label_set_text(pLbl, presetTexts[i]);
    lv_obj_set_style_text_font(pLbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(pLbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(pLbl, LV_ALIGN_CENTER, 0, -9);

    lv_obj_t* uLbl = lv_label_create(qb);
    lv_label_set_text(uLbl, shapeLaoText("ກີບ").c_str());
    lv_obj_set_style_text_font(uLbl, &notosanslao_shaped_20, 0);
    lv_obj_set_style_text_color(uLbl, lv_color_hex(0x7DD3FC), 0);
    lv_obj_align(uLbl, LV_ALIGN_BOTTOM_MID, 0, -2);
  }

  // =====================================================================
  // BOTTOM FULL-WIDTH CONFIRM QR BUTTON (464 x 50 at x = 8, y = 204)
  // =====================================================================
  vendingConfirmBtn_ = lv_btn_create(vendingGroup_);
  lv_obj_set_size(vendingConfirmBtn_, 464, 50);
  lv_obj_set_pos(vendingConfirmBtn_, 8, 204);
  lv_obj_set_style_radius(vendingConfirmBtn_, 14, 0);
  lv_obj_set_style_bg_color(vendingConfirmBtn_, lv_color_hex(0x10B981), 0);
  lv_obj_set_style_bg_grad_color(vendingConfirmBtn_, lv_color_hex(0x047857), 0);
  lv_obj_set_style_bg_grad_dir(vendingConfirmBtn_, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_bg_color(vendingConfirmBtn_, lv_color_hex(0x059669), LV_STATE_PRESSED);
  lv_obj_set_style_border_width(vendingConfirmBtn_, 2, 0);
  lv_obj_set_style_border_color(vendingConfirmBtn_, lv_color_hex(0x6EE7B7), 0);
  lv_obj_set_style_pad_all(vendingConfirmBtn_, 0, 0);
  lv_obj_add_event_cb(vendingConfirmBtn_, vendingConfirmEvent, LV_EVENT_CLICKED, nullptr);

  lv_obj_t* okBadge = lv_obj_create(vendingConfirmBtn_);
  lv_obj_set_size(okBadge, 34, 34);
  lv_obj_align(okBadge, LV_ALIGN_LEFT_MID, 14, 0);
  lv_obj_set_style_radius(okBadge, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(okBadge, lv_color_hex(0x064E3B), 0);
  lv_obj_set_style_border_width(okBadge, 2, 0);
  lv_obj_set_style_border_color(okBadge, lv_color_hex(0x6EE7B7), 0);
  lv_obj_clear_flag(okBadge, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

  lv_obj_t* okIcon = lv_label_create(okBadge);
  lv_label_set_text(okIcon, LV_SYMBOL_OK);
  lv_obj_set_style_text_font(okIcon, &lv_font_montserrat_20, 0);
  lv_obj_set_style_text_color(okIcon, lv_color_hex(0xA7F3D0), 0);
  lv_obj_center(okIcon);

  lv_obj_t* cLao = lv_label_create(vendingConfirmBtn_);
  lv_label_set_text(cLao, shapeLaoText("ຢືນຢັນສ້າງ QR Code").c_str());
  lv_obj_set_style_text_font(cLao, &notosanslao_shaped_25, 0);
  lv_obj_set_style_text_color(cLao, lv_color_hex(0xFFFFFF), 0);
  lv_obj_align(cLao, LV_ALIGN_CENTER, 16, 0);

  refreshVendingUi();
}

void WasherView::refreshSelectModeLayout() {
  const bool isWasher = (deviceMode_ == MODE_WASHER);
  const bool isDryer = (deviceMode_ == MODE_DRYER);
  const bool isSingleDryer = (deviceMode_ == MODE_SINGLE_DRYER);
  const bool isVending = (deviceMode_ == MODE_VENDING);

  for (uint8_t i = 0; i < 3; ++i) {
    optionButtons_[i].hidden(!isWasher);
    if (priceCards_[i]) {
      if (isWasher) lv_obj_clear_flag(priceCards_[i], LV_OBJ_FLAG_HIDDEN);
      else lv_obj_add_flag(priceCards_[i], LV_OBJ_FLAG_HIDDEN);
    }
  }
  if (dryerGroup_) {
    if (isDryer) lv_obj_clear_flag(dryerGroup_, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(dryerGroup_, LV_OBJ_FLAG_HIDDEN);
  }
  if (singleDryerGroup_) {
    if (isSingleDryer) lv_obj_clear_flag(singleDryerGroup_, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(singleDryerGroup_, LV_OBJ_FLAG_HIDDEN);
  }
  if (vendingGroup_) {
    if (isVending) lv_obj_clear_flag(vendingGroup_, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(vendingGroup_, LV_OBJ_FLAG_HIDDEN);
  }

  if (isDryer) {
    const String d1 = (settings_ && !settings_->dryerNo[0].isEmpty()) ? settings_->dryerNo[0] : "1";
    const String d2 = (settings_ && !settings_->dryerNo[1].isEmpty()) ? settings_->dryerNo[1] : "2";
    const String hdrLao = "ຕູ້ອົບຄູ່ (ເລືອກຕູ້ເທິງ #" + d1 + " ຫຼື ຕູ້ລຸ່ມ #" + d2 + ")";
    const String hdrEng = "Upper #" + d1 + " (Red)  |  Lower #" + d2 + " (Yellow)";
    selectTitle_.text(hdrLao.c_str());
    selectSubTitle_.text(hdrEng.c_str());
    refreshDryerCabinetUi(0, true);
    refreshDryerCabinetUi(1, true);
  } else if (isSingleDryer) {
    const String d1 = (settings_ && !settings_->dryerNo[0].isEmpty()) ? settings_->dryerNo[0] : "1";
    const String hdrLao = "ເຄື່ອງອົບດ່ຽວ #" + d1;
    const String hdrEng = "Single Dryer #" + d1 + " (Start / Extend)";
    selectTitle_.text(hdrLao.c_str());
    selectSubTitle_.text(hdrEng.c_str());
    refreshSingleDryerUi(true);
  } else if (isVending) {
    selectTitle_.text("ກະລຸນາເລືອກຈຳນວນເງິນທີ່ຕ້ອງການ");
    selectSubTitle_.text("Select amount or adjust with + / -");
    refreshVendingUi();
  } else {
    selectTitle_.text("ເລືອກຈ່າຍເງິນຕາມອຸນຫະພູມທີ່ເລືອກ");
    selectSubTitle_.text("Choose payment by temperature");
    for (uint8_t i = 0; i < 3; ++i) refreshWasherPriceCard(i);
  }
  refreshPromoUi();
}

void WasherView::refreshDryerNumbers() {
  if (deviceMode_ == MODE_DRYER || deviceMode_ == MODE_SINGLE_DRYER) {
    refreshSelectModeLayout();
  } else {
    refreshDryerCabinetUi(0, true);
    refreshDryerCabinetUi(1, true);
    refreshSingleDryerUi(true);
  }
}

void WasherView::refreshDryerCabinetUi(uint8_t cabIdx, bool forceFull) {
  if (cabIdx > 1 || !dryerCabCard_[cabIdx]) return;
  const uint32_t rem = dryerRemSec_[cabIdx];
  const uint8_t state = (rem == 0) ? 0 : (rem <= 240 ? 2 : 1);
  const uint32_t startPrice = prices_[cabIdx] > 0 ? prices_[cabIdx] : 30000;
  const uint32_t extBasePrice = prices_[cabIdx + 2] > 0 ? prices_[cabIdx + 2] : 5000;
  const uint16_t startMins = (settings_ && settings_->dryerDurationMinutes[cabIdx] > 0) ? settings_->dryerDurationMinutes[cabIdx] : 28;
  const uint16_t extMins = (settings_ && settings_->dryerDurationMinutes[cabIdx + 2] > 0) ? settings_->dryerDurationMinutes[cabIdx + 2] : 5;
  const String dNo = (settings_ && !settings_->dryerNo[cabIdx].isEmpty()) ? settings_->dryerNo[cabIdx] : String(cabIdx + 1);

  const uint32_t primaryCol = (cabIdx == 0) ? 0xD32F2F : 0xFFB300;
  const uint32_t btnTopCol  = (cabIdx == 0) ? 0xEF5350 : 0xFFCA28;
  const uint32_t btnBotCol  = (cabIdx == 0) ? 0xD32F2F : 0xFFA000;
  const uint32_t btnBrdCol  = (cabIdx == 0) ? 0xFFCDD2 : 0xFFECB3;
  const uint32_t btnShdCol  = (cabIdx == 0) ? 0x7F0000 : 0x8D4004;
  const uint32_t btnTxtCol  = (cabIdx == 0) ? 0xFFFFFF : 0x3E2723;
  const uint32_t titleCol   = (cabIdx == 0) ? 0xB71C1C : 0x8D4004;

  if (dryerNumLabel_[cabIdx]) {
    String numTxt = "#" + dNo;
    lv_label_set_text(dryerNumLabel_[cabIdx], numTxt.c_str());
  }

  if (forceFull || dryerLastState_[cabIdx] != state) {
    dryerLastState_[cabIdx] = state;
    lv_obj_t* stPill = dryerStatusBadge_[cabIdx] ? lv_obj_get_parent(dryerStatusBadge_[cabIdx]) : nullptr;

    if (state == 0) {
      dryerMult_[cabIdx] = 1;
      lv_obj_set_style_border_color(dryerCabCard_[cabIdx], lv_color_hex(primaryCol), 0);
      if (stPill) lv_obj_set_style_bg_color(stPill, lv_color_hex(0x2E7D32), 0);
      lv_label_set_text(dryerStatusBadge_[cabIdx], shapeLaoText("ພ້ອມອົບ").c_str());
      lv_obj_set_style_text_color(dryerStatusBadge_[cabIdx], lv_color_hex(0xFFFFFF), 0);

      if (dryerIconRing_[cabIdx]) lv_obj_set_style_border_color(dryerIconRing_[cabIdx], lv_color_hex(primaryCol), 0);
      if (dryerIconLabel_[cabIdx]) {
        String mStr = String(startMins) + "m";
        lv_label_set_text(dryerIconLabel_[cabIdx], mStr.c_str());
        lv_obj_set_style_text_color(dryerIconLabel_[cabIdx], lv_color_hex(titleCol), 0);
      }
      lv_obj_set_style_text_color(dryerTimerLabel_[cabIdx], lv_color_hex(titleCol), 0);
      if (dryerSubInfoLabel_[cabIdx]) {
        String info = "ກີບ (ອົບ " + String(startMins) + " ນາທີ)";
        lv_label_set_text(dryerSubInfoLabel_[cabIdx], shapeLaoText(info.c_str()).c_str());
        lv_obj_set_style_text_color(dryerSubInfoLabel_[cabIdx], lv_color_hex(0x64748B), 0);
      }

      if (dryerMultRow_[cabIdx]) lv_obj_add_flag(dryerMultRow_[cabIdx], LV_OBJ_FLAG_HIDDEN);
      if (dryerReadyStrip_[cabIdx]) {
        lv_obj_clear_flag(dryerReadyStrip_[cabIdx], LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(dryerReadyStrip_[cabIdx], lv_color_hex(0xE8F5E9), 0);
        lv_obj_set_style_border_color(dryerReadyStrip_[cabIdx], lv_color_hex(0x81C784), 0);
      }
      if (dryerReadyLabel_[cabIdx]) {
        lv_label_set_text(dryerReadyLabel_[cabIdx], shapeLaoText("ກົດປຸ່ມດ້ານລຸ່ມເພື່ອເລີ່ມອົບ").c_str());
        lv_obj_set_style_text_color(dryerReadyLabel_[cabIdx], lv_color_hex(0x1B5E20), 0);
      }

      if (dryerActionShadow_[cabIdx]) lv_obj_set_style_bg_color(dryerActionShadow_[cabIdx], lv_color_hex(btnShdCol), 0);
      lv_obj_set_style_bg_color(dryerActionBtn_[cabIdx], lv_color_hex(btnTopCol), 0);
      lv_obj_set_style_bg_grad_color(dryerActionBtn_[cabIdx], lv_color_hex(btnBotCol), 0);
      lv_obj_set_style_border_color(dryerActionBtn_[cabIdx], lv_color_hex(btnBrdCol), 0);
      lv_obj_set_style_text_color(dryerActionTitle_[cabIdx], lv_color_hex(btnTxtCol), 0);
      String btnLbl = (cabIdx == 0 ? "ກົດເລີ່ມອົບ ຕູ້ເທິງ #" : "ກົດເລີ່ມອົບ ຕູ້ລຸ່ມ #") + dNo;
      lv_label_set_text(dryerActionTitle_[cabIdx], shapeLaoText(btnLbl.c_str()).c_str());
      if (dryerActionPayBadge_[cabIdx]) lv_obj_clear_flag(dryerActionPayBadge_[cabIdx], LV_OBJ_FLAG_HIDDEN);
    } else if (state == 1) {
      lv_obj_set_style_border_color(dryerCabCard_[cabIdx], lv_color_hex(primaryCol), 0);
      if (stPill) lv_obj_set_style_bg_color(stPill, lv_color_hex(primaryCol), 0);
      lv_label_set_text(dryerStatusBadge_[cabIdx], shapeLaoText("ກຳລັງອົບ").c_str());
      lv_obj_set_style_text_color(dryerStatusBadge_[cabIdx], lv_color_hex(cabIdx == 0 ? 0xFFFFFF : 0x4A3500), 0);

      if (dryerIconRing_[cabIdx]) lv_obj_set_style_border_color(dryerIconRing_[cabIdx], lv_color_hex(primaryCol), 0);
      if (dryerIconLabel_[cabIdx]) {
        lv_label_set_text(dryerIconLabel_[cabIdx], "HOT");
        lv_obj_set_style_text_color(dryerIconLabel_[cabIdx], lv_color_hex(titleCol), 0);
      }
      lv_obj_set_style_text_color(dryerTimerLabel_[cabIdx], lv_color_hex(titleCol), 0);
      if (dryerSubInfoLabel_[cabIdx]) {
        lv_label_set_text(dryerSubInfoLabel_[cabIdx], shapeLaoText("ເວລາອົບທີ່ເຫຼືອ").c_str());
        lv_obj_set_style_text_color(dryerSubInfoLabel_[cabIdx], lv_color_hex(titleCol), 0);
      }

      if (dryerReadyStrip_[cabIdx]) lv_obj_add_flag(dryerReadyStrip_[cabIdx], LV_OBJ_FLAG_HIDDEN);
      if (dryerMultRow_[cabIdx]) lv_obj_clear_flag(dryerMultRow_[cabIdx], LV_OBJ_FLAG_HIDDEN);

      if (dryerActionShadow_[cabIdx]) lv_obj_set_style_bg_color(dryerActionShadow_[cabIdx], lv_color_hex(btnShdCol), 0);
      lv_obj_set_style_bg_color(dryerActionBtn_[cabIdx], lv_color_hex(btnTopCol), 0);
      lv_obj_set_style_bg_grad_color(dryerActionBtn_[cabIdx], lv_color_hex(btnBotCol), 0);
      lv_obj_set_style_border_color(dryerActionBtn_[cabIdx], lv_color_hex(btnBrdCol), 0);
      lv_obj_set_style_text_color(dryerActionTitle_[cabIdx], lv_color_hex(btnTxtCol), 0);
      if (dryerActionPayBadge_[cabIdx]) lv_obj_clear_flag(dryerActionPayBadge_[cabIdx], LV_OBJ_FLAG_HIDDEN);
    } else {
      lv_obj_set_style_border_color(dryerCabCard_[cabIdx], lv_color_hex(0x0284C7), 0);
      if (stPill) lv_obj_set_style_bg_color(stPill, lv_color_hex(0x0284C7), 0);
      lv_label_set_text(dryerStatusBadge_[cabIdx], shapeLaoText("ລົມເຢັນ").c_str());
      lv_obj_set_style_text_color(dryerStatusBadge_[cabIdx], lv_color_hex(0xFFFFFF), 0);

      if (dryerIconRing_[cabIdx]) lv_obj_set_style_border_color(dryerIconRing_[cabIdx], lv_color_hex(0x0284C7), 0);
      if (dryerIconLabel_[cabIdx]) {
        lv_label_set_text(dryerIconLabel_[cabIdx], "COOL");
        lv_obj_set_style_text_color(dryerIconLabel_[cabIdx], lv_color_hex(0x0284C7), 0);
      }
      lv_obj_set_style_text_color(dryerTimerLabel_[cabIdx], lv_color_hex(0x0284C7), 0);
      if (dryerSubInfoLabel_[cabIdx]) {
        lv_label_set_text(dryerSubInfoLabel_[cabIdx], shapeLaoText("ລົມເຢັນ 4 ນາທີສຸດທ້າຍ").c_str());
        lv_obj_set_style_text_color(dryerSubInfoLabel_[cabIdx], lv_color_hex(0x0284C7), 0);
      }

      if (dryerMultRow_[cabIdx]) lv_obj_add_flag(dryerMultRow_[cabIdx], LV_OBJ_FLAG_HIDDEN);
      if (dryerReadyStrip_[cabIdx]) {
        lv_obj_clear_flag(dryerReadyStrip_[cabIdx], LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(dryerReadyStrip_[cabIdx], lv_color_hex(0xE0F2FE), 0);
        lv_obj_set_style_border_color(dryerReadyStrip_[cabIdx], lv_color_hex(0x7DD3FC), 0);
      }
      if (dryerReadyLabel_[cabIdx]) {
        lv_label_set_text(dryerReadyLabel_[cabIdx], shapeLaoText("ງົດຮັບຊຳລະເງິນຕໍ່ເວລາ").c_str());
        lv_obj_set_style_text_color(dryerReadyLabel_[cabIdx], lv_color_hex(0x0369A1), 0);
      }

      if (dryerActionShadow_[cabIdx]) lv_obj_set_style_bg_color(dryerActionShadow_[cabIdx], lv_color_hex(0x475569), 0);
      lv_obj_set_style_bg_color(dryerActionBtn_[cabIdx], lv_color_hex(0x94A3B8), 0);
      lv_obj_set_style_bg_grad_color(dryerActionBtn_[cabIdx], lv_color_hex(0x64748B), 0);
      lv_obj_set_style_border_color(dryerActionBtn_[cabIdx], lv_color_hex(0xCBD5E1), 0);
      lv_obj_set_style_text_color(dryerActionTitle_[cabIdx], lv_color_hex(0xFFFFFF), 0);
      lv_label_set_text(dryerActionTitle_[cabIdx], shapeLaoText("ລໍຖ້າຈົບຮອບອົບ").c_str());
      lv_label_set_text(dryerActionPrice_[cabIdx], "COOL-DOWN (4m)");
      if (dryerActionPayBadge_[cabIdx]) lv_obj_add_flag(dryerActionPayBadge_[cabIdx], LV_OBJ_FLAG_HIDDEN);
    }
  }

  const PromoThemePalette& pal = getPromoThemePalette(promoState_.themeId);
  if (state == 0) {
    if (dryerIconLabel_[cabIdx]) {
      String mStr = String(startMins) + "m";
      lv_label_set_text(dryerIconLabel_[cabIdx], mStr.c_str());
    }
    if (dryerSubInfoLabel_[cabIdx]) {
      String info = "ກີບ (ອົບ " + String(startMins) + " ນາທີ)";
      lv_label_set_text(dryerSubInfoLabel_[cabIdx], shapeLaoText(info.c_str()).c_str());
    }
    if (dryerReadyLabel_[cabIdx]) {
      String extInfo = "ຕໍ່ເວລາ +" + String(extMins) + "m • " + numberFormat(extBasePrice) + " LAK";
      lv_label_set_text(dryerReadyLabel_[cabIdx], shapeLaoText(extInfo.c_str()).c_str());
    }
    String numOnly = numberFormat(startPrice);
    String priceStr = numOnly + " LAK";
    lv_label_set_text(dryerTimerLabel_[cabIdx], numOnly.c_str());
    lv_label_set_text(dryerActionPrice_[cabIdx], priceStr.c_str());

    uint32_t origUnit = 0;
    if (hasSlotPromoDiscount(promoState_, cabIdx, startPrice, &origUnit)) {
      if (dryerActionOrigPrice_[cabIdx]) {
        String origStr = numberFormat(origUnit);
        lv_label_set_text(dryerActionOrigPrice_[cabIdx], origStr.c_str());
        lv_obj_clear_flag(dryerActionOrigPrice_[cabIdx], LV_OBJ_FLAG_HIDDEN);
      }
      if (dryerPromoBadge_[cabIdx]) {
        lv_obj_set_style_bg_color(dryerPromoBadge_[cabIdx], lv_color_hex(pal.badgeBg), 0);
        if (dryerPromoBadgeLabel_[cabIdx]) {
          char badgeBuf[24];
          formatAsciiPromoBadge(promoState_, badgeBuf, sizeof(badgeBuf), true);
          lv_label_set_text(dryerPromoBadgeLabel_[cabIdx], badgeBuf);
          lv_obj_set_style_text_color(dryerPromoBadgeLabel_[cabIdx], lv_color_hex(pal.badgeText), 0);
        }
        lv_obj_clear_flag(dryerPromoBadge_[cabIdx], LV_OBJ_FLAG_HIDDEN);
      }
      lv_obj_set_style_text_color(dryerActionPrice_[cabIdx], lv_color_hex(0xDC2626), 0);
      lv_obj_align(dryerActionPrice_[cabIdx], LV_ALIGN_BOTTOM_LEFT, 6, -3);
    } else {
      if (dryerActionOrigPrice_[cabIdx]) lv_obj_add_flag(dryerActionOrigPrice_[cabIdx], LV_OBJ_FLAG_HIDDEN);
      if (dryerPromoBadge_[cabIdx]) lv_obj_add_flag(dryerPromoBadge_[cabIdx], LV_OBJ_FLAG_HIDDEN);
      lv_obj_set_style_text_color(dryerActionPrice_[cabIdx], lv_color_hex(titleCol), 0);
      lv_obj_align(dryerActionPrice_[cabIdx], LV_ALIGN_LEFT_MID, 10, 0);
    }
  } else {
    char tbuf[16];
    snprintf(tbuf, sizeof(tbuf), "%02lu:%02lu", static_cast<unsigned long>(rem / 60U), static_cast<unsigned long>(rem % 60U));
    lv_label_set_text(dryerTimerLabel_[cabIdx], tbuf);
    if (state == 1) {
      uint8_t m = dryerMult_[cabIdx];
      if (m < 1) m = 1;
      if (m > 10) m = 10;
      char mbuf[24];
      snprintf(mbuf, sizeof(mbuf), "x%u (+%um)", static_cast<unsigned>(m), static_cast<unsigned>(m * extMins));
      lv_label_set_text(dryerMultLabel_[cabIdx], mbuf);
      String actTitle = "ກົດຕໍ່ເວລາ #" + dNo + " (x" + String(m) + ")";
      lv_label_set_text(dryerActionTitle_[cabIdx], shapeLaoText(actTitle.c_str()).c_str());
      String extPriceStr = numberFormat(extBasePrice * m) + " LAK";
      lv_label_set_text(dryerActionPrice_[cabIdx], extPriceStr.c_str());

      uint32_t origUnit = 0;
      if (hasSlotPromoDiscount(promoState_, static_cast<uint8_t>(cabIdx + 2), extBasePrice, &origUnit)) {
        if (dryerActionOrigPrice_[cabIdx]) {
          String origStr = numberFormat(origUnit * m);
          lv_label_set_text(dryerActionOrigPrice_[cabIdx], origStr.c_str());
          lv_obj_clear_flag(dryerActionOrigPrice_[cabIdx], LV_OBJ_FLAG_HIDDEN);
        }
        if (dryerPromoBadge_[cabIdx]) {
          lv_obj_set_style_bg_color(dryerPromoBadge_[cabIdx], lv_color_hex(pal.badgeBg), 0);
          if (dryerPromoBadgeLabel_[cabIdx]) {
            char badgeBuf[24];
            formatAsciiPromoBadge(promoState_, badgeBuf, sizeof(badgeBuf), true);
            lv_label_set_text(dryerPromoBadgeLabel_[cabIdx], badgeBuf);
            lv_obj_set_style_text_color(dryerPromoBadgeLabel_[cabIdx], lv_color_hex(pal.badgeText), 0);
          }
          lv_obj_clear_flag(dryerPromoBadge_[cabIdx], LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_set_style_text_color(dryerActionPrice_[cabIdx], lv_color_hex(0xDC2626), 0);
        lv_obj_align(dryerActionPrice_[cabIdx], LV_ALIGN_BOTTOM_LEFT, 6, -3);
      } else {
        if (dryerActionOrigPrice_[cabIdx]) lv_obj_add_flag(dryerActionOrigPrice_[cabIdx], LV_OBJ_FLAG_HIDDEN);
        if (dryerPromoBadge_[cabIdx]) lv_obj_add_flag(dryerPromoBadge_[cabIdx], LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_text_color(dryerActionPrice_[cabIdx], lv_color_hex(titleCol), 0);
        lv_obj_align(dryerActionPrice_[cabIdx], LV_ALIGN_LEFT_MID, 10, 0);
      }
    } else {
      if (dryerActionOrigPrice_[cabIdx]) lv_obj_add_flag(dryerActionOrigPrice_[cabIdx], LV_OBJ_FLAG_HIDDEN);
      if (dryerPromoBadge_[cabIdx]) lv_obj_add_flag(dryerPromoBadge_[cabIdx], LV_OBJ_FLAG_HIDDEN);
      lv_obj_set_style_text_color(dryerActionPrice_[cabIdx], lv_color_hex(0x475569), 0);
      lv_obj_align(dryerActionPrice_[cabIdx], LV_ALIGN_LEFT_MID, 10, 0);
    }
  }
}

void WasherView::refreshSingleDryerUi(bool forceFull) {
  if (!singleDryerCard_) return;
  const uint32_t rem = dryerRemSec_[0];
  const uint8_t state = (rem == 0) ? 0 : (rem <= 240 ? 2 : 1);
  const uint32_t startPrice = prices_[0] > 0 ? prices_[0] : 30000;
  const uint32_t extBasePrice = prices_[1] > 0 ? prices_[1] : 5000;
  const uint16_t startMins = (settings_ && settings_->singleDryerDurationMinutes[0] > 0) ? settings_->singleDryerDurationMinutes[0] : 28;
  const uint16_t extMins = (settings_ && settings_->singleDryerDurationMinutes[1] > 0) ? settings_->singleDryerDurationMinutes[1] : 5;
  const String dNo = (settings_ && !settings_->dryerNo[0].isEmpty()) ? settings_->dryerNo[0] : String("1");

  if (singleDryerNumLabel_) {
    String numTxt = "#" + dNo;
    lv_label_set_text(singleDryerNumLabel_, numTxt.c_str());
  }

  if (forceFull || singleDryerLastState_ != state) {
    singleDryerLastState_ = state;
    if (state == 0) {
      dryerMult_[0] = 1;
      lv_obj_set_style_border_color(singleDryerCard_, lv_color_hex(0xD32F2F), 0);
      if (singleDryerStatusPill_) lv_obj_set_style_bg_color(singleDryerStatusPill_, lv_color_hex(0x2E7D32), 0);
      if (singleDryerStatusLabel_) {
        lv_obj_set_style_text_font(singleDryerStatusLabel_, &notosanslao_shaped_20, 0);
        lv_label_set_text(singleDryerStatusLabel_, shapeLaoText("ວ່າງ").c_str());
        lv_obj_set_style_text_color(singleDryerStatusLabel_, lv_color_hex(0xFFFFFF), 0);
      }
      if (singleDryerIconRing_) lv_obj_set_style_border_color(singleDryerIconRing_, lv_color_hex(0xD32F2F), 0);
      if (singleDryerIconLabel_) {
        String mStr = String(startMins) + "m";
        lv_label_set_text(singleDryerIconLabel_, mStr.c_str());
        lv_obj_set_style_text_color(singleDryerIconLabel_, lv_color_hex(0xB71C1C), 0);
      }
      lv_obj_set_style_text_color(singleDryerMainLabel_, lv_color_hex(0xB71C1C), 0);
      if (singleDryerSubLabel_) {
        String info = "ກີບ (ອົບ " + String(startMins) + " ນາທີ)";
        lv_label_set_text(singleDryerSubLabel_, shapeLaoText(info.c_str()).c_str());
        lv_obj_set_style_text_color(singleDryerSubLabel_, lv_color_hex(0x64748B), 0);
      }

      if (singleDryerMultRow_) lv_obj_add_flag(singleDryerMultRow_, LV_OBJ_FLAG_HIDDEN);
      if (singleDryerReadyStrip_) {
        lv_obj_clear_flag(singleDryerReadyStrip_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(singleDryerReadyStrip_, lv_color_hex(0xE8F5E9), 0);
        lv_obj_set_style_border_color(singleDryerReadyStrip_, lv_color_hex(0x81C784), 0);
      }
      if (singleDryerReadyLabel_) {
        lv_label_set_text(singleDryerReadyLabel_, shapeLaoText("ກົດປຸ່ມດ້ານລຸ່ມເພື່ອເລີ່ມອົບ").c_str());
        lv_obj_set_style_text_color(singleDryerReadyLabel_, lv_color_hex(0x1B5E20), 0);
      }

      if (singleDryerActionShadow_) lv_obj_set_style_bg_color(singleDryerActionShadow_, lv_color_hex(0x7F0000), 0);
      lv_obj_set_style_bg_color(singleDryerActionBtn_, lv_color_hex(0xEF5350), 0);
      lv_obj_set_style_bg_grad_color(singleDryerActionBtn_, lv_color_hex(0xD32F2F), 0);
      lv_obj_set_style_border_color(singleDryerActionBtn_, lv_color_hex(0xFFCDD2), 0);
      String btnLbl = "ກົດເລີ່ມອົບ ເຄື່ອງອົບດ່ຽວ #" + dNo;
      lv_label_set_text(singleDryerActionTitle_, shapeLaoText(btnLbl.c_str()).c_str());
      if (singleDryerActionPayBadge_) lv_obj_clear_flag(singleDryerActionPayBadge_, LV_OBJ_FLAG_HIDDEN);
    } else if (state == 1) {
      lv_obj_set_style_border_color(singleDryerCard_, lv_color_hex(0xD32F2F), 0);
      if (singleDryerStatusPill_) lv_obj_set_style_bg_color(singleDryerStatusPill_, lv_color_hex(0xD32F2F), 0);
      if (singleDryerStatusLabel_) {
        lv_obj_set_style_text_font(singleDryerStatusLabel_, &notosanslao_shaped_20, 0);
        lv_label_set_text(singleDryerStatusLabel_, shapeLaoText("ກຳລັງອົບ").c_str());
        lv_obj_set_style_text_color(singleDryerStatusLabel_, lv_color_hex(0xFFFFFF), 0);
      }
      if (singleDryerIconRing_) lv_obj_set_style_border_color(singleDryerIconRing_, lv_color_hex(0xD32F2F), 0);
      if (singleDryerIconLabel_) {
        lv_label_set_text(singleDryerIconLabel_, "HOT");
        lv_obj_set_style_text_color(singleDryerIconLabel_, lv_color_hex(0xB71C1C), 0);
      }
      lv_obj_set_style_text_color(singleDryerMainLabel_, lv_color_hex(0xB71C1C), 0);
      if (singleDryerSubLabel_) {
        lv_label_set_text(singleDryerSubLabel_, shapeLaoText("ເວລາອົບທີ່ເຫຼືອ").c_str());
        lv_obj_set_style_text_color(singleDryerSubLabel_, lv_color_hex(0xB71C1C), 0);
      }

      if (singleDryerReadyStrip_) lv_obj_add_flag(singleDryerReadyStrip_, LV_OBJ_FLAG_HIDDEN);
      if (singleDryerMultRow_) lv_obj_clear_flag(singleDryerMultRow_, LV_OBJ_FLAG_HIDDEN);

      if (singleDryerActionShadow_) lv_obj_set_style_bg_color(singleDryerActionShadow_, lv_color_hex(0x7F0000), 0);
      lv_obj_set_style_bg_color(singleDryerActionBtn_, lv_color_hex(0xEF5350), 0);
      lv_obj_set_style_bg_grad_color(singleDryerActionBtn_, lv_color_hex(0xD32F2F), 0);
      lv_obj_set_style_border_color(singleDryerActionBtn_, lv_color_hex(0xFFCDD2), 0);
      if (singleDryerActionPayBadge_) lv_obj_clear_flag(singleDryerActionPayBadge_, LV_OBJ_FLAG_HIDDEN);
    } else {
      lv_obj_set_style_border_color(singleDryerCard_, lv_color_hex(0x0284C7), 0);
      if (singleDryerStatusPill_) lv_obj_set_style_bg_color(singleDryerStatusPill_, lv_color_hex(0x0284C7), 0);
      if (singleDryerStatusLabel_) {
        lv_obj_set_style_text_font(singleDryerStatusLabel_, &lv_font_montserrat_14, 0);
        lv_label_set_text(singleDryerStatusLabel_, "COOL-DOWN");
        lv_obj_set_style_text_color(singleDryerStatusLabel_, lv_color_hex(0xFFFFFF), 0);
      }
      if (singleDryerIconRing_) lv_obj_set_style_border_color(singleDryerIconRing_, lv_color_hex(0x0284C7), 0);
      if (singleDryerIconLabel_) {
        lv_label_set_text(singleDryerIconLabel_, "COOL");
        lv_obj_set_style_text_color(singleDryerIconLabel_, lv_color_hex(0x0284C7), 0);
      }
      lv_obj_set_style_text_color(singleDryerMainLabel_, lv_color_hex(0x0284C7), 0);
      if (singleDryerSubLabel_) {
        lv_label_set_text(singleDryerSubLabel_, shapeLaoText("ລົມເຢັນ 4 ນາທີສຸດທ້າຍ").c_str());
        lv_obj_set_style_text_color(singleDryerSubLabel_, lv_color_hex(0x0284C7), 0);
      }

      if (singleDryerMultRow_) lv_obj_add_flag(singleDryerMultRow_, LV_OBJ_FLAG_HIDDEN);
      if (singleDryerReadyStrip_) {
        lv_obj_clear_flag(singleDryerReadyStrip_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(singleDryerReadyStrip_, lv_color_hex(0xE0F2FE), 0);
        lv_obj_set_style_border_color(singleDryerReadyStrip_, lv_color_hex(0x7DD3FC), 0);
      }
      if (singleDryerReadyLabel_) {
        lv_label_set_text(singleDryerReadyLabel_, shapeLaoText("ງົດຮັບຊຳລະເງິນຕໍ່ເວລາ").c_str());
        lv_obj_set_style_text_color(singleDryerReadyLabel_, lv_color_hex(0x0369A1), 0);
      }

      if (singleDryerActionShadow_) lv_obj_set_style_bg_color(singleDryerActionShadow_, lv_color_hex(0x475569), 0);
      lv_obj_set_style_bg_color(singleDryerActionBtn_, lv_color_hex(0x94A3B8), 0);
      lv_obj_set_style_bg_grad_color(singleDryerActionBtn_, lv_color_hex(0x64748B), 0);
      lv_obj_set_style_border_color(singleDryerActionBtn_, lv_color_hex(0xCBD5E1), 0);
      lv_label_set_text(singleDryerActionTitle_, shapeLaoText("ລໍຖ້າຈົບຮອບອົບ (COOL-DOWN)").c_str());
      lv_label_set_text(singleDryerActionPrice_, "COOL-DOWN (4m)");
      lv_obj_set_style_text_color(singleDryerActionPrice_, lv_color_hex(0x475569), 0);
      if (singleDryerActionPayBadge_) lv_obj_add_flag(singleDryerActionPayBadge_, LV_OBJ_FLAG_HIDDEN);
    }
  }

  const PromoThemePalette& pal = getPromoThemePalette(promoState_.themeId);
  uint32_t origTotal = 0;
  bool showPromo = false;

  if (state == 0) {
    if (singleDryerIconLabel_) {
      String mStr = String(startMins) + "m";
      lv_label_set_text(singleDryerIconLabel_, mStr.c_str());
    }
    if (singleDryerSubLabel_) {
      String info = "ກີບ (ອົບ " + String(startMins) + " ນາທີ)";
      lv_label_set_text(singleDryerSubLabel_, shapeLaoText(info.c_str()).c_str());
    }
    if (singleDryerReadyLabel_) {
      String readyTxt = "ຕໍ່ເວລາ +" + String(extMins) + " ນາທີ = " + numberFormat(extBasePrice) + " LAK";
      lv_label_set_text(singleDryerReadyLabel_, shapeLaoText(readyTxt.c_str()).c_str());
    }
    String numOnly = numberFormat(startPrice);
    String priceStr = numOnly + " LAK";
    lv_label_set_text(singleDryerMainLabel_, numOnly.c_str());
    lv_label_set_text(singleDryerActionPrice_, priceStr.c_str());
    uint32_t origUnit = 0;
    if (hasSlotPromoDiscount(promoState_, 0, startPrice, &origUnit)) {
      origTotal = origUnit;
      showPromo = true;
    }
  } else {
    char tbuf[16];
    snprintf(tbuf, sizeof(tbuf), "%02lu:%02lu", static_cast<unsigned long>(rem / 60U), static_cast<unsigned long>(rem % 60U));
    lv_label_set_text(singleDryerMainLabel_, tbuf);
    if (state == 1) {
      uint8_t m = dryerMult_[0];
      if (m < 1) m = 1;
      if (m > 10) m = 10;
      char mbuf[24];
      snprintf(mbuf, sizeof(mbuf), "x%u (+%um)", static_cast<unsigned>(m), static_cast<unsigned>(m * extMins));
      lv_label_set_text(singleDryerMultLabel_, mbuf);
      String actTitle = "ກົດຕໍ່ເວລາ ເຄື່ອງອົບດ່ຽວ #" + dNo + " (x" + String(m) + ")";
      lv_label_set_text(singleDryerActionTitle_, shapeLaoText(actTitle.c_str()).c_str());
      String extPriceStr = numberFormat(extBasePrice * m) + " LAK";
      lv_label_set_text(singleDryerActionPrice_, extPriceStr.c_str());
      uint32_t origUnit = 0;
      if (hasSlotPromoDiscount(promoState_, 1, extBasePrice, &origUnit)) {
        origTotal = origUnit * m;
        showPromo = true;
      }
    }
  }

  if (showPromo) {
    lv_obj_set_width(singleDryerMainLabel_, 230);
    lv_obj_set_width(singleDryerSubLabel_, 230);
    String origStr = numberFormat(origTotal) + " LAK";
    if (singleDryerPromoBadge_) {
      lv_obj_set_style_bg_color(singleDryerPromoBadge_, lv_color_hex(pal.badgeBg), 0);
      if (singleDryerPromoBadgeLabel_) {
        char badgeBuf[24];
        formatAsciiPromoBadge(promoState_, badgeBuf, sizeof(badgeBuf), true);
        lv_label_set_text(singleDryerPromoBadgeLabel_, badgeBuf);
        lv_obj_set_style_text_color(singleDryerPromoBadgeLabel_, lv_color_hex(pal.badgeText), 0);
      }
      lv_obj_clear_flag(singleDryerPromoBadge_, LV_OBJ_FLAG_HIDDEN);
    }
    if (singleDryerOrigPriceLabel_) {
      lv_label_set_text(singleDryerOrigPriceLabel_, origStr.c_str());
      lv_obj_clear_flag(singleDryerOrigPriceLabel_, LV_OBJ_FLAG_HIDDEN);
    }
    if (singleDryerActionOrigPrice_) {
      lv_label_set_text(singleDryerActionOrigPrice_, origStr.c_str());
      lv_obj_clear_flag(singleDryerActionOrigPrice_, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_set_style_text_color(singleDryerActionPrice_, lv_color_hex(0xDC2626), 0);
  } else {
    lv_obj_set_width(singleDryerMainLabel_, 350);
    lv_obj_set_width(singleDryerSubLabel_, 350);
    if (singleDryerPromoBadge_) lv_obj_add_flag(singleDryerPromoBadge_, LV_OBJ_FLAG_HIDDEN);
    if (singleDryerOrigPriceLabel_) lv_obj_add_flag(singleDryerOrigPriceLabel_, LV_OBJ_FLAG_HIDDEN);
    if (singleDryerActionOrigPrice_) lv_obj_add_flag(singleDryerActionOrigPrice_, LV_OBJ_FLAG_HIDDEN);
    if (state != 2) {
      lv_obj_set_style_text_color(singleDryerActionPrice_, lv_color_hex(0xB71C1C), 0);
    }
  }
}

void WasherView::refreshWasherPriceCard(uint8_t idx) {
  if (idx >= 3) return;
  static const uint32_t kCardAccentColors[3] = {0x1A8CFF, 0xF09B0A, 0xFF5522};
  const uint32_t price = prices_[idx];
  String text = (price > 0) ? (numberFormat(price) + " LAK") : String("-- LAK");
  priceLabels_[idx].text(text.c_str());

  uint32_t origPrice = 0;
  if (hasSlotPromoDiscount(promoState_, idx, price, &origPrice)) {
    const PromoThemePalette& pal = getPromoThemePalette(promoState_.themeId);
    const bool isRoyal = (promoState_.themeId == PROMO_THEME_ROYAL);
    char badgeBuf[24];
    formatAsciiPromoBadge(promoState_, badgeBuf, sizeof(badgeBuf), true);

    priceLabels_[idx].textColor(pal.bg);
    priceLabels_[idx].align(Align::TopCenter, 0, 4);
    if (priceCards_[idx]) {
      lv_obj_set_style_border_color(priceCards_[idx], lv_color_hex(pal.bg), 0);
    }
    if (priceRibbons_[idx]) {
      lv_obj_set_style_bg_color(priceRibbons_[idx], lv_color_hex(isRoyal ? 0x1E3A8A : pal.bg), 0);
    }
    if (priceOrigLabels_[idx]) {
      String origStr = numberFormat(origPrice);
      lv_label_set_text(priceOrigLabels_[idx], origStr.c_str());
      lv_obj_set_style_text_color(priceOrigLabels_[idx], lv_color_hex(isRoyal ? 0xDBEAFE : 0xE2E8F0), 0);
      lv_obj_clear_flag(priceOrigLabels_[idx], LV_OBJ_FLAG_HIDDEN);
    }
    if (priceRibbonLabels_[idx]) {
      lv_label_set_text(priceRibbonLabels_[idx], badgeBuf);
      lv_obj_set_style_text_color(priceRibbonLabels_[idx], lv_color_hex(isRoyal ? 0xFACC15 : pal.badgeBg), 0);
      lv_obj_set_style_text_decor(priceRibbonLabels_[idx], LV_TEXT_DECOR_NONE, 0);
      lv_obj_align(priceRibbonLabels_[idx], LV_ALIGN_RIGHT_MID, -6, 0);
    }
    if (washerPromoBadge_[idx]) {
      lv_obj_set_style_bg_color(washerPromoBadge_[idx], lv_color_hex(pal.badgeBg), 0);
      if (washerPromoBadgeLabel_[idx]) {
        lv_label_set_text(washerPromoBadgeLabel_[idx], badgeBuf);
        lv_obj_set_style_text_color(washerPromoBadgeLabel_[idx], lv_color_hex(pal.badgeText), 0);
      }
      lv_obj_clear_flag(washerPromoBadge_[idx], LV_OBJ_FLAG_HIDDEN);
    }
  } else {
    priceLabels_[idx].textColor(0x0B2239);
    priceLabels_[idx].align(Align::TopCenter, 0, 6);
    if (priceCards_[idx]) {
      lv_obj_set_style_border_color(priceCards_[idx], lv_color_hex(kCardAccentColors[idx]), 0);
    }
    if (priceRibbons_[idx]) {
      lv_obj_set_style_bg_color(priceRibbons_[idx], lv_color_hex(kCardAccentColors[idx]), 0);
    }
    if (priceOrigLabels_[idx]) {
      lv_obj_add_flag(priceOrigLabels_[idx], LV_OBJ_FLAG_HIDDEN);
    }
    if (priceRibbonLabels_[idx]) {
      lv_label_set_text(priceRibbonLabels_[idx], "PRICE");
      lv_obj_set_style_text_color(priceRibbonLabels_[idx], lv_color_hex(0xFFFFFF), 0);
      lv_obj_set_style_text_decor(priceRibbonLabels_[idx], LV_TEXT_DECOR_NONE, 0);
      lv_obj_center(priceRibbonLabels_[idx]);
    }
    if (washerPromoBadge_[idx]) {
      lv_obj_add_flag(washerPromoBadge_[idx], LV_OBJ_FLAG_HIDDEN);
    }
  }
}

void WasherView::refreshPromoUi() {
  const bool showBanner = promoState_.active && promoState_.showBanner;
  const PromoThemePalette& pal = getPromoThemePalette(promoState_.themeId);
  char compactBadge[24];
  formatAsciiPromoBadge(promoState_, compactBadge, sizeof(compactBadge), true);
  const char* rawText = (promoState_.text[0] != '\0') ? promoState_.text : "ໂປຣໂມຊັ້ນພິເສດ";
  const String shapedText = shapeLaoText(rawText);

  // Keep Page::Home 100% clean (promo banner is displayed on Select & QR pages only)
  if (homePromoBar_) {
    lv_obj_add_flag(homePromoBar_, LV_OBJ_FLAG_HIDDEN);
  }

  if (selectPromoPill_) {
    if (showBanner) {
      lv_obj_set_style_bg_color(selectPromoPill_, lv_color_hex(pal.bg), 0);
      lv_obj_set_style_border_color(selectPromoPill_, lv_color_hex(pal.border), 0);
      if (selectPromoBadge_) lv_obj_set_style_bg_color(selectPromoBadge_, lv_color_hex(pal.badgeBg), 0);
      if (selectPromoBadgeLabel_) {
        lv_label_set_text(selectPromoBadgeLabel_, compactBadge);
        lv_obj_set_style_text_color(selectPromoBadgeLabel_, lv_color_hex(pal.badgeText), 0);
      }
      if (selectPromoText_) {
        lv_label_set_text(selectPromoText_, shapedText.c_str());
        lv_obj_set_style_text_color(selectPromoText_, lv_color_hex(pal.text), 0);
      }
      lv_obj_clear_flag(selectPromoPill_, LV_OBJ_FLAG_HIDDEN);
      selectSubTitle_.hidden(true);
    } else {
      lv_obj_add_flag(selectPromoPill_, LV_OBJ_FLAG_HIDDEN);
      selectSubTitle_.hidden(false);
    }
  }

  for (uint8_t i = 0; i < 3; ++i) {
    refreshWasherPriceCard(i);
  }
  refreshDryerCabinetUi(0, true);
  refreshDryerCabinetUi(1, true);
  refreshSingleDryerUi(true);
  refreshVendingUi();

  if (currentPage_ == Page::SelectBank) {
    updateSelectBankInfo(qrSelectedOption_);
  } else if (currentPage_ == Page::QrCode) {
    updateQrInfo(qrSelectedOption_);
  }
}

void WasherView::setPromo(const PromoState& promo) {
  promoState_ = promo;
  refreshPromoUi();
}

uint32_t WasherView::effectiveVendingStep() const {
  const uint32_t lakP = (settings_ && settings_->lakPerPulse >= 50) ? settings_->lakPerPulse : 5000;
  uint32_t step = (settings_ && settings_->vendingStep > 0) ? settings_->vendingStep : lakP;
  if (step < lakP) step = lakP;
  if (lakP > 0 && (step % lakP) != 0) {
    step = ((step + (lakP / 2)) / lakP) * lakP;
    if (step < lakP) step = lakP;
  }
  return step > 0 ? step : 100;
}

void WasherView::refreshVendingUi() {
  const uint32_t step = effectiveVendingStep();
  uint32_t minAmt = (settings_ && settings_->vendingMin > 0) ? settings_->vendingMin : step;
  if (minAmt < step) minAmt = step;
  if ((minAmt % step) != 0) minAmt = ((minAmt + step - 1) / step) * step;

  uint32_t maxAmt = (settings_ && settings_->vendingMax > 0) ? settings_->vendingMax : 100000;
  if (maxAmt < minAmt) maxAmt = minAmt;
  if ((maxAmt % step) != 0) maxAmt = (maxAmt / step) * step;
  if (maxAmt < minAmt) maxAmt = minAmt;

  if (vendingAmount_ < minAmt) vendingAmount_ = minAmt;
  if (vendingAmount_ > maxAmt) vendingAmount_ = maxAmt;
  if (step > 0 && (vendingAmount_ % step) != 0) {
    vendingAmount_ = ((vendingAmount_ + (step / 2)) / step) * step;
    if (vendingAmount_ < minAmt) vendingAmount_ = minAmt;
    if (vendingAmount_ > maxAmt) vendingAmount_ = maxAmt;
  }
  customAmount_ = vendingAmount_;

  uint32_t maxSteps = (step > 0) ? (maxAmt / step) : 20U;
  if (maxSteps < 1U) maxSteps = 1U;
  uint32_t mults[6] = {1, 2, 3, 5, 10, 20};
  if (maxSteps <= 6U) {
    for (uint8_t i = 0; i < 6; ++i) mults[i] = i + 1U;
  } else if (maxSteps < 20U) {
    mults[0] = 1U;
    mults[1] = 2U;
    mults[2] = 3U;
    mults[3] = (maxSteps >= 8U) ? 5U : 4U;
    uint32_t mid = (mults[3] + maxSteps) / 2U;
    if (mid <= mults[3]) mid = mults[3] + 1U;
    if (mid >= maxSteps) mid = maxSteps - 1U;
    mults[4] = mid;
    mults[5] = maxSteps;
  }

  for (uint8_t i = 0; i < 6; ++i) {
    const uint32_t val = step * mults[i];
    vendingPresetVals_[i] = (val <= maxAmt) ? val : maxAmt;
    const bool validBtn = (val <= maxAmt) && (i == 0 || val > step * mults[i - 1]);
    if (vendingPresetBtns_[i]) {
      if (validBtn) {
        lv_obj_clear_flag(vendingPresetBtns_[i], LV_OBJ_FLAG_HIDDEN);
        const bool isSelected = (vendingAmount_ == vendingPresetVals_[i]);
        lv_obj_set_style_bg_color(vendingPresetBtns_[i], lv_color_hex(isSelected ? 0x0369A1 : 0x162642), 0);
        lv_obj_set_style_bg_grad_color(vendingPresetBtns_[i], lv_color_hex(isSelected ? 0x075985 : 0x0D1729), 0);
        lv_obj_set_style_border_color(vendingPresetBtns_[i], lv_color_hex(isSelected ? 0x38BDF8 : 0x2B4C7E), 0);
      } else {
        lv_obj_add_flag(vendingPresetBtns_[i], LV_OBJ_FLAG_HIDDEN);
      }
    }
    if (vendingPresetLabels_[i]) {
      String btnTxt = numberFormat(vendingPresetVals_[i]);
      lv_label_set_text(vendingPresetLabels_[i], btnTxt.c_str());
    }
  }

  if (!vendingAmountLabel_) return;
  String amtStr = numberFormat(vendingAmount_);
  lv_label_set_text(vendingAmountLabel_, amtStr.c_str());

  const uint32_t finalPay = promoState_.computeVendingPromoPrice(vendingAmount_);
  if (promoState_.active && finalPay < vendingAmount_ && vendingPromoPayBox_) {
    const PromoThemePalette& pal = getPromoThemePalette(promoState_.themeId);
    lv_obj_align(vendingAmountLabel_, LV_ALIGN_TOP_MID, 0, 6);
    if (vendingUnitLabel_) lv_obj_add_flag(vendingUnitLabel_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_bg_color(vendingPromoPayBox_, lv_color_hex(pal.bg), 0);
    lv_obj_set_style_border_color(vendingPromoPayBox_, lv_color_hex(pal.border), 0);
    if (vendingPromoBadge_) lv_obj_set_style_bg_color(vendingPromoBadge_, lv_color_hex(pal.badgeBg), 0);
    if (vendingPromoBadgeLabel_) {
      char badgeBuf[24];
      formatAsciiPromoBadge(promoState_, badgeBuf, sizeof(badgeBuf), true);
      lv_label_set_text(vendingPromoBadgeLabel_, badgeBuf);
      lv_obj_set_style_text_color(vendingPromoBadgeLabel_, lv_color_hex(pal.badgeText), 0);
    }
    if (vendingPromoPayLabel_) {
      String payStr = "ຈ່າຍ " + numberFormat(finalPay) + " ₭";
      lv_label_set_text(vendingPromoPayLabel_, shapeLaoText(payStr.c_str()).c_str());
      lv_obj_set_style_text_color(vendingPromoPayLabel_, lv_color_hex(pal.text), 0);
    }
    lv_obj_clear_flag(vendingPromoPayBox_, LV_OBJ_FLAG_HIDDEN);
  } else {
    lv_obj_align(vendingAmountLabel_, LV_ALIGN_CENTER, 0, -10);
    if (vendingUnitLabel_) lv_obj_clear_flag(vendingUnitLabel_, LV_OBJ_FLAG_HIDDEN);
    if (vendingPromoPayBox_) lv_obj_add_flag(vendingPromoPayBox_, LV_OBJ_FLAG_HIDDEN);
  }
}

void WasherView::setDeviceMode(uint8_t mode) {
  if (mode > MODE_SINGLE_DRYER) mode = MODE_WASHER;
  deviceMode_ = mode;
  if (settings_) settings_->deviceMode = mode;
  if (deviceMode_ == MODE_SINGLE_DRYER && selectedOptionTab_ >= 2) {
    selectedOptionTab_ = 0;
  }
  refreshSelectModeLayout();
  updateModeSelectorUi();
  updateOptionTabDisplay();
  refreshTimerTabUi();
}

void WasherView::setDryerRemaining(uint8_t cabIdx, uint32_t seconds) {
  if (cabIdx > 1) return;
  dryerRemSec_[cabIdx] = seconds;
  if (deviceMode_ == MODE_DRYER) {
    refreshDryerCabinetUi(cabIdx, false);
  } else if (deviceMode_ == MODE_SINGLE_DRYER && cabIdx == 0) {
    refreshSingleDryerUi(false);
  }
}

void WasherView::setCustomAmount(uint32_t amount) {
  customAmount_ = amount;
  vendingAmount_ = amount;
  refreshVendingUi();
}

void WasherView::setSuccessText(const char* text) {
  if (text) successText_.text(text);
}

void WasherView::updateModeSelectorUi() {
  for (uint8_t m = 0; m < 4; ++m) {
    if (modeBtns_[m]) {
      lv_obj_set_style_bg_color(modeBtns_[m], lv_color_hex(m == deviceMode_ ? 0x20A765 : 0x263746), 0);
    }
  }
  if (modeLockLabel_) {
    if (mqttConnected_) {
      lv_label_set_text(modeLockLabel_, shapeLaoText("ສະຖານະ: ອອນໄລນ໌ (ກົດປ່ຽນໂໝດໄດ້ທັນທີ)").c_str());
      lv_obj_set_style_text_color(modeLockLabel_, lv_color_hex(0x20A765), 0);
    } else {
      lv_label_set_text(modeLockLabel_, shapeLaoText("ສະຖານະ: ອອບໄລນ໌ (ຫ້າມປ່ຽນໂໝດ ຕ້ອງເຊື່ອມຕໍ່ເວັບກ່ອນ)").c_str());
      lv_obj_set_style_text_color(modeLockLabel_, lv_color_hex(0xE85D55), 0);
    }
  }
}

void WasherView::buildSelectBankPage() {
  configurePage(selectBank_, 0xB8DCFA);
  lv_obj_set_style_bg_grad_color(selectBank_.native(), lv_color_hex(0xE2F1FD), LV_PART_MAIN);
  lv_obj_set_style_bg_grad_dir(selectBank_.native(), LV_GRAD_DIR_VER, LV_PART_MAIN);

  selectBankTitle_.parent(selectBank_);
  selectBankTitle_.font(&notosanslao_shaped_20);
  selectBankTitle_.textColor(0x0B2239);
  selectBankTitle_.align(Align::TopLeft, 108, 8);
  lv_obj_set_width(selectBankTitle_.native(), 314);
  lv_obj_set_style_text_align(selectBankTitle_.native(), LV_TEXT_ALIGN_CENTER, 0);

  selectBankDivider_ = lv_obj_create(selectBank_.native());
  lv_obj_set_size(selectBankDivider_, 314, 2);
  lv_obj_set_pos(selectBankDivider_, 108, 58);
  lv_obj_set_style_bg_color(selectBankDivider_, lv_color_hex(0x5CA2DC), 0);
  lv_obj_set_style_border_width(selectBankDivider_, 0, 0);
  lv_obj_clear_flag(selectBankDivider_, LV_OBJ_FLAG_SCROLLABLE);

  selectBankSubTitle_.parent(selectBank_);
  selectBankSubTitle_.font(&lv_font_montserrat_14);
  selectBankSubTitle_.textColor(0x2B4C6B);
  selectBankSubTitle_.text("Select Bank or E-Wallet (Phajay)");
  lv_obj_set_width(selectBankSubTitle_.native(), 314);
  lv_obj_set_style_text_align(selectBankSubTitle_.native(), LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_pos(selectBankSubTitle_.native(), 108, 36);

  selectBankBack_.parent(selectBank_);
  selectBankBack_.size(96, 48);
  selectBankBack_.align(Align::TopLeft, 8, 8);
  selectBankBack_.color(0x0A5C9E);
  selectBankBack_.radius(8);
  selectBankBack_.text(LV_SYMBOL_LEFT " BACK");
  selectBankBack_.label().font(&lv_font_montserrat_20);
  selectBankBack_.onClicked(backClicked, this);

  // Compact Top-Right Countdown Timer Pill on Screen 3a (Page::SelectBank)
  selectBankTimerPill_ = lv_obj_create(selectBank_.native());
  lv_obj_set_size(selectBankTimerPill_, 46, 26);
  lv_obj_set_pos(selectBankTimerPill_, 426, 10);
  lv_obj_set_style_radius(selectBankTimerPill_, 7, 0);
  lv_obj_set_style_bg_color(selectBankTimerPill_, lv_color_hex(0x0B2239), 0);
  lv_obj_set_style_bg_opa(selectBankTimerPill_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(selectBankTimerPill_, 1, 0);
  lv_obj_set_style_border_color(selectBankTimerPill_, lv_color_hex(0x38BDF8), 0);
  lv_obj_set_style_pad_all(selectBankTimerPill_, 0, 0);
  lv_obj_clear_flag(selectBankTimerPill_, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

  selectBankTimerLabel_ = lv_label_create(selectBankTimerPill_);
  lv_label_set_text_fmt(selectBankTimerLabel_, "%us", static_cast<unsigned>(config::PageTimeoutMs / 1000U));
  lv_obj_set_style_text_font(selectBankTimerLabel_, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(selectBankTimerLabel_, lv_color_hex(0xFBBF24), 0);
  lv_obj_center(selectBankTimerLabel_);

  static const char* kBankCodes[6] = {"bcel", "jdb", "ldb", "ib", "stb", "m-money"};
  static const char* kBankNames[6] = {"BCEL OnePay", "JDB Yes Pay", "LDB Trust", "IB Cool", "ST Bank", "M-MoneyX"};
  static const uint32_t kBankColors[6] = {0xE11D48, 0x0284C7, 0x2563EB, 0x7C3AED, 0x059669, 0xEA580C};
  static const lv_img_dsc_t* kBankIcons48[6] = {
    &img_bank_bcel_48, &img_bank_jdb_48, &img_bank_ldb_48,
    &img_bank_ib_48, &img_bank_stb_48, &img_bank_mmoney_48
  };

  for (uint8_t i = 0; i < 6; ++i) {
    const int col = i % 3;
    const int row = i / 3;
    const int xPos = 12 + col * 156;
    const int yPos = 66 + row * 106;

    lv_obj_t* card = lv_obj_create(selectBank_.native());
    bankCards_[i] = card;
    lv_obj_set_size(card, 144, 98);
    lv_obj_set_pos(card, xPos, yPos);
    lv_obj_set_style_radius(card, 12, 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(kBankColors[i]), 0);
    lv_obj_set_style_shadow_width(card, 12, 0);
    lv_obj_set_style_shadow_opa(card, LV_OPA_20, 0);
    lv_obj_set_style_shadow_color(card, lv_color_hex(0x173E59), 0);
    lv_obj_set_style_shadow_ofs_y(card, 4, 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_set_style_translate_y(card, 2, LV_STATE_PRESSED);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(card, bankCardClicked, LV_EVENT_CLICKED, const_cast<char*>(kBankCodes[i]));

    lv_obj_t* icon = lv_img_create(card);
    lv_img_set_src(icon, kBankIcons48[i]);
    lv_obj_align(icon, LV_ALIGN_TOP_MID, 0, 8);
    lv_obj_clear_flag(icon, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* pill = lv_obj_create(card);
    lv_obj_set_size(pill, 128, 24);
    lv_obj_align(pill, LV_ALIGN_BOTTOM_MID, 0, -7);
    lv_obj_set_style_radius(pill, 12, 0);
    lv_obj_set_style_bg_color(pill, lv_color_hex(kBankColors[i]), 0);
    lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(pill, 0, 0);
    lv_obj_set_style_pad_all(pill, 0, 0);
    lv_obj_clear_flag(pill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(pill, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* lbl = lv_label_create(pill);
    lv_label_set_text(lbl, kBankNames[i]);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(lbl);
  }

  selectBankBottomBar_ = lv_obj_create(selectBank_.native());
  lv_obj_set_size(selectBankBottomBar_, 480, 40);
  lv_obj_set_pos(selectBankBottomBar_, 0, 280);
  lv_obj_set_style_radius(selectBankBottomBar_, 0, 0);
  lv_obj_set_style_bg_color(selectBankBottomBar_, lv_color_hex(0x005CB3), 0);
  lv_obj_set_style_bg_opa(selectBankBottomBar_, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(selectBankBottomBar_, 0, 0);
  lv_obj_set_style_pad_all(selectBankBottomBar_, 0, 0);
  lv_obj_clear_flag(selectBankBottomBar_, LV_OBJ_FLAG_SCROLLABLE);

  selectBankInfoLabel_.parent(selectBank_);
  lv_obj_set_parent(selectBankInfoLabel_.native(), selectBankBottomBar_);
  selectBankInfoLabel_.font(&notosanslao_shaped_20);
  selectBankInfoLabel_.textColor(0xFFFFFF);
  selectBankInfoLabel_.align(Align::Center, 0, 0);
  lv_obj_set_style_text_align(selectBankInfoLabel_.native(), LV_TEXT_ALIGN_CENTER, 0);
}

void WasherView::buildPinPage() {
  configurePage(pinPage_, 0x101820);
  pinBack_.parent(pinPage_);
  pinBack_.text("<  ຍ້ອນກັບ");
  pinBack_.label().font(&notosanslao_shaped_25);
  pinBack_.size(120, 44);
  pinBack_.align(Align::TopLeft, 5, 7);
  pinBack_.color(0x263746);
  pinBack_.onClicked(backClicked, this);
  pinTitle_.parent(pinPage_);
  pinTitle_.font(&notosanslao_shaped_25);
  pinTitle_.textColor(0xFFFFFF);
  pinTitle_.align(Align::TopCenter, 0, 8);
  pinDots_.parent(pinPage_);
  pinDots_.font(&lv_font_montserrat_20);
  pinDots_.text("_ _ _ _");
  pinDots_.textColor(0x52D3A5);
  pinDots_.align(Align::TopCenter, 0, 52);
  pinError_.parent(pinPage_);
  pinError_.font(&notosanslao_shaped_25);
  pinError_.textColor(0xFF6B62);
  pinError_.align(Align::BottomCenter, 0, -4);

  const char keys[12] = {'1','2','3','4','5','6','7','8','9','C','0','E'};
  for (uint8_t i = 0; i < 12; ++i) {
    lv_obj_t* button = lv_btn_create(pinPage_.native());
    pinKeys_[i] = button;
    lv_obj_set_size(button, 78, 44);
    lv_obj_set_pos(button, 113 + (i % 3) * 86, 92 + (i / 3) * 50);
    lv_obj_set_style_radius(button, 5, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(keys[i] == 'E' ? 0x24A148 : 0x263746), 0);
    lv_obj_add_event_cb(button, pinKeyEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<uintptr_t>(keys[i])));
    lv_obj_t* label = lv_label_create(button);
    lv_label_set_text(label, keys[i] == 'E' ? LV_SYMBOL_OK : (keys[i] == 'C' ? LV_SYMBOL_CLOSE : String(keys[i]).c_str()));
    lv_obj_center(label);
  }
}

lv_obj_t* WasherView::makeLabel(lv_obj_t* parent, const char* text, int x, int y, const lv_font_t* font) {
  lv_obj_t* label = lv_label_create(parent);
  const String shapedText = shapeLaoText(text);
  lv_label_set_text(label, shapedText.c_str());
  lv_obj_set_pos(label, x, y);
  lv_obj_set_style_text_color(label, lv_color_hex(0x1C2B36), 0);
  if (font) lv_obj_set_style_text_font(label, font, 0);
  return label;
}

lv_obj_t* WasherView::makeTextArea(lv_obj_t* parent, int x, int y, int width, const char* text, bool password) {
  lv_obj_t* input = lv_textarea_create(parent);
  lv_obj_set_size(input, width, 40);
  lv_obj_set_pos(input, x, y);
  lv_textarea_set_one_line(input, true);
  lv_textarea_set_text(input, text ? text : "");
  lv_textarea_set_password_mode(input, password);
  return input;
}

void WasherView::buildSettings() {
  configurePage(settingsPage_, 0xE9EEF2);
  settingsBack_.parent(settingsPage_);
  settingsBack_.text("EXIT");
  settingsBack_.label().font(&lv_font_montserrat_20);
  settingsBack_.size(96, 40);
  settingsBack_.align(Align::TopLeft, 4, 5);
  settingsBack_.color(0xC73934);
  settingsBack_.onClicked(backClicked, this);
  saveButton_.parent(settingsPage_);
  saveButton_.size(44, 38);
  saveButton_.align(Align::TopRight, -4, 3);
  saveButton_.color(0x24A148);
  saveButton_.onClicked(saveClicked, this);
  lv_obj_t* title = makeLabel(settingsPage_.native(), (String("SETTINGS (") + config::FirmwareVersion + ")").c_str(), 176, 13, &lv_font_montserrat_14);
  lv_obj_set_style_text_color(title, lv_color_hex(0x1C2B36), 0);

  tabView_ = lv_tabview_create(settingsPage_.native(), LV_DIR_TOP, 38);
  lv_obj_set_size(tabView_, 480, 276);
  lv_obj_set_pos(tabView_, 0, 44);
  lv_obj_set_style_radius(tabView_, 0, 0);
  lv_obj_t* wifiTab = lv_tabview_add_tab(tabView_, "WiFi");
  lv_obj_t* pinTab = lv_tabview_add_tab(tabView_, "PIN");
  lv_obj_t* optionTab = lv_tabview_add_tab(tabView_, "OPTION");
  lv_obj_t* terminalTab = lv_tabview_add_tab(tabView_, "MQTT");
  lv_obj_t* timerTab = lv_tabview_add_tab(tabView_, "TIMER");
  lv_obj_t* displayTab = lv_tabview_add_tab(tabView_, "DISPLAY");

  // WiFi 1
  makeLabel(wifiTab, "WiFi 1", 8, 4, &lv_font_montserrat_14);
  
  wifiSwitch_[0] = lv_switch_create(wifiTab);
  lv_obj_set_size(wifiSwitch_[0], 38, 22);
  lv_obj_set_pos(wifiSwitch_[0], 56, 2);
  if (settings_->wifiEnabled1) lv_obj_add_state(wifiSwitch_[0], LV_STATE_CHECKED);
  lv_obj_add_event_cb(wifiSwitch_[0], wifiSwitchEvent, LV_EVENT_VALUE_CHANGED, reinterpret_cast<void*>(0));

  wifiBadge_[0] = makeLabel(wifiTab, "OFFLINE", 98, 4, &lv_font_montserrat_14);
  lv_obj_set_style_text_color(wifiBadge_[0], lv_color_hex(0x8A9BA8), 0);

  wifiScanBtn_[0] = lv_btn_create(wifiTab);
  lv_obj_set_size(wifiScanBtn_[0], 66, 28);
  lv_obj_set_pos(wifiScanBtn_[0], 158, 0);
  lv_obj_set_style_bg_color(wifiScanBtn_[0], lv_color_hex(0x1686C3), 0);
  lv_obj_add_event_cb(wifiScanBtn_[0], wifiScanEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(0));
  lv_obj_t* scanLabel1 = lv_label_create(wifiScanBtn_[0]);
  lv_label_set_text(scanLabel1, shapeLaoText("ຄົ້ນຫາ").c_str());
  lv_obj_set_style_text_font(scanLabel1, &notosanslao_shaped_20, 0);
  lv_obj_center(scanLabel1);

  wifiSsidInput_ = makeTextArea(wifiTab, 8, 34, 216, settings_->wifiSsid.c_str());

  wifiPasswordInput_ = makeTextArea(wifiTab, 8, 76, 174, settings_->wifiPassword.c_str(), true);
  wifiPassToggle_[0] = lv_btn_create(wifiTab);
  lv_obj_set_size(wifiPassToggle_[0], 38, 40);
  lv_obj_set_pos(wifiPassToggle_[0], 186, 76);
  lv_obj_set_style_bg_color(wifiPassToggle_[0], lv_color_hex(0x506271), 0);
  lv_obj_add_event_cb(wifiPassToggle_[0], wifiPassToggleEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(0));
  lv_obj_t* eyeLabel1 = lv_label_create(wifiPassToggle_[0]);
  lv_label_set_text(eyeLabel1, LV_SYMBOL_EYE_OPEN);
  lv_obj_center(eyeLabel1);

  lv_obj_t* useBtn1 = lv_btn_create(wifiTab);
  lv_obj_set_size(useBtn1, 216, 32);
  lv_obj_set_pos(useBtn1, 8, 118);
  lv_obj_set_style_bg_color(useBtn1, lv_color_hex(0x24A148), 0);
  lv_obj_add_event_cb(useBtn1, wifiConnectEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(0));
  lv_obj_t* useLabel1 = lv_label_create(useBtn1);
  lv_label_set_text(useLabel1, shapeLaoText("ເຊື່ອມຕໍ່ WiFi 1").c_str());
  lv_obj_set_style_text_font(useLabel1, &notosanslao_shaped_20, 0);
  lv_obj_center(useLabel1);

  // WiFi 2
  makeLabel(wifiTab, "WiFi 2", 236, 4, &lv_font_montserrat_14);

  wifiSwitch_[1] = lv_switch_create(wifiTab);
  lv_obj_set_size(wifiSwitch_[1], 38, 22);
  lv_obj_set_pos(wifiSwitch_[1], 284, 2);
  if (settings_->wifiEnabled2) lv_obj_add_state(wifiSwitch_[1], LV_STATE_CHECKED);
  lv_obj_add_event_cb(wifiSwitch_[1], wifiSwitchEvent, LV_EVENT_VALUE_CHANGED, reinterpret_cast<void*>(1));

  wifiBadge_[1] = makeLabel(wifiTab, "OFFLINE", 326, 4, &lv_font_montserrat_14);
  lv_obj_set_style_text_color(wifiBadge_[1], lv_color_hex(0x8A9BA8), 0);

  wifiScanBtn_[1] = lv_btn_create(wifiTab);
  lv_obj_set_size(wifiScanBtn_[1], 66, 28);
  lv_obj_set_pos(wifiScanBtn_[1], 386, 0);
  lv_obj_set_style_bg_color(wifiScanBtn_[1], lv_color_hex(0x1686C3), 0);
  lv_obj_add_event_cb(wifiScanBtn_[1], wifiScanEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(1));
  lv_obj_t* scanLabel2 = lv_label_create(wifiScanBtn_[1]);
  lv_label_set_text(scanLabel2, shapeLaoText("ຄົ້ນຫາ").c_str());
  lv_obj_set_style_text_font(scanLabel2, &notosanslao_shaped_20, 0);
  lv_obj_center(scanLabel2);

  wifiSsid2Input_ = makeTextArea(wifiTab, 236, 34, 216, settings_->wifiSsid2.c_str());

  wifiPassword2Input_ = makeTextArea(wifiTab, 236, 76, 174, settings_->wifiPassword2.c_str(), true);
  wifiPassToggle_[1] = lv_btn_create(wifiTab);
  lv_obj_set_size(wifiPassToggle_[1], 38, 40);
  lv_obj_set_pos(wifiPassToggle_[1], 414, 76);
  lv_obj_set_style_bg_color(wifiPassToggle_[1], lv_color_hex(0x506271), 0);
  lv_obj_add_event_cb(wifiPassToggle_[1], wifiPassToggleEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(1));
  lv_obj_t* eyeLabel2 = lv_label_create(wifiPassToggle_[1]);
  lv_label_set_text(eyeLabel2, LV_SYMBOL_EYE_OPEN);
  lv_obj_center(eyeLabel2);

  lv_obj_t* useBtn2 = lv_btn_create(wifiTab);
  lv_obj_set_size(useBtn2, 216, 32);
  lv_obj_set_pos(useBtn2, 236, 118);
  lv_obj_set_style_bg_color(useBtn2, lv_color_hex(0x24A148), 0);
  lv_obj_add_event_cb(useBtn2, wifiConnectEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(1));
  lv_obj_t* useLabel2 = lv_label_create(useBtn2);
  lv_label_set_text(useLabel2, shapeLaoText("ເຊື່ອມຕໍ່ WiFi 2").c_str());
  lv_obj_set_style_text_font(useLabel2, &notosanslao_shaped_20, 0);
  lv_obj_center(useLabel2);

  wifiStatusLabel_ = makeLabel(wifiTab, "ສະຖານະ: ບໍ່ໄດ້ເຊື່ອມຕໍ່ (Offline)", 8, 156, &notosanslao_shaped_20);
  lv_obj_set_style_text_color(wifiStatusLabel_, lv_color_hex(0xE85D55), 0);

  makeLabel(pinTab, "ຕັ້ງລະຫັດ PIN ໃໝ່", 12, 10, &notosanslao_shaped_25);
  pinInput_ = makeTextArea(pinTab, 12, 60, 220, settings_->settingsPin.c_str(), true);
  lv_textarea_set_max_length(pinInput_, 8);
  makeLabel(pinTab, "ກົດ SAVE ເພື່ອບັນທຶກ", 12, 115, &notosanslao_shaped_25);

  // New OPTION Tab: 4-Mode Selector Bar + Option Selector (1..4) + Pulse Count Adjuster + Pulse Timing (ON/OFF ms)
  lv_obj_set_style_pad_all(optionTab, 4, 0);
  lv_obj_clear_flag(optionTab, LV_OBJ_FLAG_SCROLLABLE);

  static const uint8_t kModeOrder[4] = {MODE_WASHER, MODE_DRYER, MODE_SINGLE_DRYER, MODE_VENDING};
  static const char* kModeTitles[4] = {"ຕູ້ຊັກ", "ອົບຄູ່", "ອົບດ່ຽວ", "ຂາຍສິນຄ້າ"};
  for (uint8_t idx = 0; idx < 4; ++idx) {
    const uint8_t m = kModeOrder[idx];
    modeBtns_[m] = lv_btn_create(optionTab);
    lv_obj_set_size(modeBtns_[m], 108, 28);
    lv_obj_set_pos(modeBtns_[m], 8 + idx * 114, 0);
    lv_obj_set_style_pad_all(modeBtns_[m], 0, 0);
    lv_obj_set_style_radius(modeBtns_[m], 6, 0);
    lv_obj_set_style_bg_color(modeBtns_[m], lv_color_hex(m == deviceMode_ ? 0x20A765 : 0x263746), 0);
    lv_obj_add_event_cb(modeBtns_[m], modeBtnEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<uintptr_t>(m)));
    lv_obj_t* mLbl = lv_label_create(modeBtns_[m]);
    lv_label_set_text(mLbl, shapeLaoText(kModeTitles[idx]).c_str());
    lv_obj_set_style_text_font(mLbl, &notosanslao_shaped_20, 0);
    lv_obj_set_style_text_color(mLbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(mLbl);
  }

  modeLockLabel_ = makeLabel(optionTab, "ສະຖານະ: ຕ້ອງເຊື່ອມຕໍ່ເວັບ (Online) ຈຶ່ງປ່ຽນໂໝດໄດ້", 8, 29, &notosanslao_shaped_20);
  lv_obj_set_style_text_color(modeLockLabel_, lv_color_hex(0xE85D55), 0);

  const char* optNames[4] = {"OPT 1", "OPT 2", "OPT 3", "OPT 4"};
  for (uint8_t i = 0; i < 4; ++i) {
    optionTabBtns_[i] = lv_btn_create(optionTab);
    lv_obj_set_size(optionTabBtns_[i], 108, 28);
    lv_obj_set_pos(optionTabBtns_[i], 8 + i * 114, 51);
    lv_obj_set_style_radius(optionTabBtns_[i], 6, 0);
    lv_obj_set_style_bg_color(optionTabBtns_[i], lv_color_hex(i == 0 ? 0x1686C3 : 0x263746), 0);
    lv_obj_add_event_cb(optionTabBtns_[i], optionTabSelectEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<uintptr_t>(i)));
    lv_obj_t* btnLbl = lv_label_create(optionTabBtns_[i]);
    optionTabBtnLabels_[i] = btnLbl;
    lv_label_set_text(btnLbl, optNames[i]);
    lv_obj_set_style_text_font(btnLbl, &lv_font_montserrat_14, 0);
    lv_obj_center(btnLbl);
  }

  // Value display and adjustment card
  lv_obj_t* optCard = lv_obj_create(optionTab);
  lv_obj_set_size(optCard, 452, 76);
  lv_obj_set_pos(optCard, 8, 82);
  lv_obj_set_style_bg_color(optCard, lv_color_hex(0x1B2A38), 0);
  lv_obj_set_style_border_color(optCard, lv_color_hex(0x2D3E4F), 0);
  lv_obj_set_style_border_width(optCard, 1, 0);
  lv_obj_set_style_radius(optCard, 8, 0);
  lv_obj_set_style_pad_all(optCard, 4, 0);
  lv_obj_clear_flag(optCard, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* optTitle = lv_label_create(optCard);
  optionCardTitleLabel_ = optTitle;
  lv_label_set_text(optTitle, shapeLaoText("ຈຳນວນກົດ Pulse (IO45/IO46):").c_str());
  lv_obj_set_style_text_font(optTitle, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(optTitle, lv_color_hex(0x52D3A5), 0);
  lv_obj_set_pos(optTitle, 6, 0);

  // Buttons: [-5] [-1] [ VALUE ] [+1] [+5] [ TEST ]
  const struct { const char* label; int diff; int x; uint32_t color; } adjBtns[] = {
    {"-5", -5, 6, 0x263746},
    {"-1", -1, 68, 0x263746},
    {"+1", +1, 240, 0x263746},
    {"+5", +5, 302, 0x263746},
  };

  for (int i = 0; i < 4; ++i) {
    lv_obj_t* b = lv_btn_create(optCard);
    lv_obj_set_size(b, 56, 34);
    lv_obj_set_pos(b, adjBtns[i].x, 28);
    lv_obj_set_style_bg_color(b, lv_color_hex(adjBtns[i].color), 0);
    lv_obj_set_style_radius(b, 6, 0);
    lv_obj_add_event_cb(b, optionPulseAdjustEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<intptr_t>(adjBtns[i].diff)));
    lv_obj_add_event_cb(b, optionPulseAdjustEvent, LV_EVENT_LONG_PRESSED_REPEAT, reinterpret_cast<void*>(static_cast<intptr_t>(adjBtns[i].diff)));
    lv_obj_t* l = lv_label_create(b);
    optionAdjBtnLabels_[i] = l;
    lv_label_set_text(l, adjBtns[i].label);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
    lv_obj_center(l);
  }

  // Center Value Display Box
  lv_obj_t* valBox = lv_obj_create(optCard);
  lv_obj_set_size(valBox, 102, 34);
  lv_obj_set_pos(valBox, 131, 28);
  lv_obj_set_style_bg_color(valBox, lv_color_hex(0x101820), 0);
  lv_obj_set_style_border_color(valBox, lv_color_hex(0x20A765), 0);
  lv_obj_set_style_border_width(valBox, 2, 0);
  lv_obj_set_style_radius(valBox, 6, 0);
  lv_obj_clear_flag(valBox, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(valBox, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(valBox, optionValueBoxClicked, LV_EVENT_CLICKED, this);

  optionPulseLabel_ = lv_label_create(valBox);
  lv_label_set_text_fmt(optionPulseLabel_, "%u", settings_->pulseCount[0]);
  lv_obj_set_style_text_font(optionPulseLabel_, &lv_font_montserrat_20, 0);
  lv_obj_set_style_text_color(optionPulseLabel_, lv_color_hex(0xFFFFFF), 0);
  lv_obj_center(optionPulseLabel_);

  // TEST Button
  lv_obj_t* testBtn = lv_btn_create(optCard);
  lv_obj_set_size(testBtn, 72, 34);
  lv_obj_set_pos(testBtn, 364, 28);
  lv_obj_set_style_bg_color(testBtn, lv_color_hex(0xE05D44), 0);
  lv_obj_set_style_radius(testBtn, 6, 0);
  lv_obj_add_event_cb(testBtn, optionTestRelayEvent, LV_EVENT_CLICKED, nullptr);
  lv_obj_t* testLbl = lv_label_create(testBtn);
  lv_label_set_text(testLbl, "TEST");
  lv_obj_set_style_text_font(testLbl, &lv_font_montserrat_14, 0);
  lv_obj_center(testLbl);

  // Pulse Timing / Frequency Card (ON ms & OFF ms)
  lv_obj_t* timingCard = lv_obj_create(optionTab);
  lv_obj_set_size(timingCard, 452, 64);
  lv_obj_set_pos(timingCard, 8, 161);
  lv_obj_set_style_bg_color(timingCard, lv_color_hex(0x1B2A38), 0);
  lv_obj_set_style_border_color(timingCard, lv_color_hex(0x2D3E4F), 0);
  lv_obj_set_style_border_width(timingCard, 1, 0);
  lv_obj_set_style_radius(timingCard, 8, 0);
  lv_obj_set_style_pad_all(timingCard, 4, 0);
  lv_obj_clear_flag(timingCard, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* timingTitle = lv_label_create(timingCard);
  lv_label_set_text(timingTitle, shapeLaoText("ຄວາມຖີ່ Pulse (ON / OFF ມິນລີວິນາທີ):").c_str());
  lv_obj_set_style_text_font(timingTitle, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(timingTitle, lv_color_hex(0xFBBF24), 0);
  lv_obj_set_pos(timingTitle, 6, -2);

  pulseFreqLabel_ = lv_label_create(timingCard);
  lv_obj_set_style_text_font(pulseFreqLabel_, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(pulseFreqLabel_, lv_color_hex(0x38BDF8), 0);
  lv_obj_align(pulseFreqLabel_, LV_ALIGN_TOP_RIGHT, -6, 2);

  // Left: ON (ms) [-10] [ 80 ms ] [+10]
  lv_obj_t* onTitle = lv_label_create(timingCard);
  lv_label_set_text(onTitle, "ON:");
  lv_obj_set_style_text_font(onTitle, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(onTitle, lv_color_hex(0x38BDF8), 0);
  lv_obj_set_pos(onTitle, 6, 30);

  const struct { const char* txt; int code; int x; uint32_t col; } tBtns[4] = {
    {"-10", 1, 36,  0xC73934},
    {"+10", 2, 172, 0x1686C3},
    {"-10", 3, 260, 0xC73934},
    {"+10", 4, 396, 0x1686C3},
  };
  for (int i = 0; i < 4; ++i) {
    lv_obj_t* tb = lv_btn_create(timingCard);
    lv_obj_set_size(tb, 42, 30);
    lv_obj_set_pos(tb, tBtns[i].x, 24);
    lv_obj_set_style_bg_color(tb, lv_color_hex(tBtns[i].col), 0);
    lv_obj_set_style_radius(tb, 6, 0);
    lv_obj_add_event_cb(tb, pulseTimingAdjustEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<intptr_t>(tBtns[i].code)));
    lv_obj_add_event_cb(tb, pulseTimingAdjustEvent, LV_EVENT_LONG_PRESSED_REPEAT, reinterpret_cast<void*>(static_cast<intptr_t>(tBtns[i].code)));
    lv_obj_t* tl = lv_label_create(tb);
    lv_label_set_text(tl, tBtns[i].txt);
    lv_obj_set_style_text_font(tl, &lv_font_montserrat_14, 0);
    lv_obj_center(tl);
  }

  lv_obj_t* onBox = lv_obj_create(timingCard);
  lv_obj_set_size(onBox, 86, 30);
  lv_obj_set_pos(onBox, 82, 24);
  lv_obj_set_style_bg_color(onBox, lv_color_hex(0x101820), 0);
  lv_obj_set_style_border_color(onBox, lv_color_hex(0x38BDF8), 0);
  lv_obj_set_style_border_width(onBox, 1, 0);
  lv_obj_set_style_radius(onBox, 6, 0);
  lv_obj_set_style_pad_all(onBox, 0, 0);
  lv_obj_clear_flag(onBox, LV_OBJ_FLAG_SCROLLABLE);

  pulseOnValLabel_ = lv_label_create(onBox);
  lv_obj_set_style_text_font(pulseOnValLabel_, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(pulseOnValLabel_, lv_color_hex(0xFFD700), 0);
  lv_obj_center(pulseOnValLabel_);

  // Right: OFF (ms) [-10] [ 120 ms ] [+10]
  lv_obj_t* offTitle = lv_label_create(timingCard);
  lv_label_set_text(offTitle, "OFF:");
  lv_obj_set_style_text_font(offTitle, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(offTitle, lv_color_hex(0xFBBF24), 0);
  lv_obj_set_pos(offTitle, 222, 30);

  lv_obj_t* offBox = lv_obj_create(timingCard);
  lv_obj_set_size(offBox, 86, 30);
  lv_obj_set_pos(offBox, 306, 24);
  lv_obj_set_style_bg_color(offBox, lv_color_hex(0x101820), 0);
  lv_obj_set_style_border_color(offBox, lv_color_hex(0xFBBF24), 0);
  lv_obj_set_style_border_width(offBox, 1, 0);
  lv_obj_set_style_radius(offBox, 6, 0);
  lv_obj_set_style_pad_all(offBox, 0, 0);
  lv_obj_clear_flag(offBox, LV_OBJ_FLAG_SCROLLABLE);

  pulseOffValLabel_ = lv_label_create(offBox);
  lv_obj_set_style_text_font(pulseOffValLabel_, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(pulseOffValLabel_, lv_color_hex(0xFFD700), 0);
  lv_obj_center(pulseOffValLabel_);

  updateOptionTabDisplay();
  updatePulseTimingDisplay();

  makeLabel(terminalTab, "TID:", 6, 12, &lv_font_montserrat_14);
  terminalInput_ = makeTextArea(terminalTab, 54, 2, 180, settings_->terminalId.c_str());
  makeLabel(terminalTab, "PORT:", 246, 12, &lv_font_montserrat_14);
  mqttPortInput_ = makeTextArea(terminalTab, 304, 2, 140, String(settings_->mqttPort).c_str());

  makeLabel(terminalTab, "HOST:", 6, 58, &lv_font_montserrat_14);
  mqttHostInput_ = makeTextArea(terminalTab, 58, 48, 386, settings_->mqttHost.c_str());

  makeLabel(terminalTab, "USER:", 6, 104, &lv_font_montserrat_14);
  mqttUserInput_ = makeTextArea(terminalTab, 58, 94, 152, settings_->mqttUser.c_str());
  makeLabel(terminalTab, "PASS:", 218, 104, &lv_font_montserrat_14);
  mqttPassInput_ = makeTextArea(terminalTab, 270, 94, 132, settings_->mqttPassword.c_str(), true);
  mqttPassToggle_ = lv_btn_create(terminalTab);
  lv_obj_set_size(mqttPassToggle_, 38, 40);
  lv_obj_set_pos(mqttPassToggle_, 406, 94);
  lv_obj_set_style_bg_color(mqttPassToggle_, lv_color_hex(0x506271), 0);
  lv_obj_add_event_cb(mqttPassToggle_, wifiPassToggleEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(2));
  lv_obj_t* eyeLabelMqtt = lv_label_create(mqttPassToggle_);
  lv_label_set_text(eyeLabelMqtt, LV_SYMBOL_EYE_OPEN);
  lv_obj_center(eyeLabelMqtt);

  makeLabel(terminalTab, "ກົດປຸ່ມ SAVE ເທິງຂວາ ເພື່ອບັນທຶກ TID & MQTT", 8, 144, &notosanslao_shaped_20);

  String timeOptions;
  for (uint16_t n = 1; n <= 180; ++n) { if (n > 1) timeOptions += '\n'; timeOptions += n; }
  for (uint8_t i = 0; i < 4; ++i) {
    timerRowOptLabels_[i] = makeLabel(timerTab, ("OPTION " + String(i + 1)).c_str(), 4, 8 + i * 48, &lv_font_montserrat_14);
    timeDropdown_[i] = lv_dropdown_create(timerTab);
    lv_dropdown_set_options(timeDropdown_[i], timeOptions.c_str());
    lv_obj_set_size(timeDropdown_[i], 120, 38);
    lv_obj_set_pos(timeDropdown_[i], 144, i * 48);
    makeLabel(timerTab, "ນາທີ", 276, 6 + i * 48, &notosanslao_shaped_25);
  }
  refreshTimerTabUi();

  lv_obj_set_style_pad_all(displayTab, 8, 0);
  lv_obj_clear_flag(displayTab, LV_OBJ_FLAG_SCROLLABLE);

  // ---- Brightness Control Row ----
  makeLabel(displayTab, "ປັບຄວາມສະຫວ່າງຈໍ", 8, 0, &notosanslao_shaped_20);
  brightnessValue_ = makeLabel(displayTab, String(settings_->brightness).c_str(), 400, 2, &lv_font_montserrat_20);

  lv_obj_t* brMinusBtn = lv_btn_create(displayTab);
  lv_obj_set_size(brMinusBtn, 52, 36);
  lv_obj_set_pos(brMinusBtn, 8, 28);
  lv_obj_set_style_bg_color(brMinusBtn, lv_color_hex(0x263746), 0);
  lv_obj_set_style_radius(brMinusBtn, 6, 0);
  lv_obj_add_event_cb(brMinusBtn, brightnessStepEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<intptr_t>(-15)));
  lv_obj_t* brMinusLbl = lv_label_create(brMinusBtn);
  lv_label_set_text(brMinusLbl, LV_SYMBOL_MINUS);
  lv_obj_center(brMinusLbl);

  brightnessSlider_ = lv_slider_create(displayTab);
  lv_obj_set_size(brightnessSlider_, 310, 16);
  lv_obj_set_pos(brightnessSlider_, 76, 38);
  lv_slider_set_range(brightnessSlider_, 10, 255);
  lv_slider_set_value(brightnessSlider_, settings_->brightness, LV_ANIM_OFF);
  lv_obj_add_event_cb(brightnessSlider_, brightnessEvent, LV_EVENT_VALUE_CHANGED, this);

  lv_obj_t* brPlusBtn = lv_btn_create(displayTab);
  lv_obj_set_size(brPlusBtn, 52, 36);
  lv_obj_set_pos(brPlusBtn, 402, 28);
  lv_obj_set_style_bg_color(brPlusBtn, lv_color_hex(0x1686C3), 0);
  lv_obj_set_style_radius(brPlusBtn, 6, 0);
  lv_obj_add_event_cb(brPlusBtn, brightnessStepEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<intptr_t>(+15)));
  lv_obj_t* brPlusLbl = lv_label_create(brPlusBtn);
  lv_label_set_text(brPlusLbl, LV_SYMBOL_PLUS);
  lv_obj_center(brPlusLbl);

  // ---- Volume Control Row ----
  makeLabel(displayTab, "ປັບລະດັບສຽງບິບ", 8, 72, &notosanslao_shaped_20);
  volumeValue_ = makeLabel(displayTab, (String(settings_->volume) + "%").c_str(), 394, 74, &lv_font_montserrat_20);

  lv_obj_t* volMinusBtn = lv_btn_create(displayTab);
  lv_obj_set_size(volMinusBtn, 52, 36);
  lv_obj_set_pos(volMinusBtn, 8, 100);
  lv_obj_set_style_bg_color(volMinusBtn, lv_color_hex(0x263746), 0);
  lv_obj_set_style_radius(volMinusBtn, 6, 0);
  lv_obj_add_event_cb(volMinusBtn, volumeStepEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<intptr_t>(-10)));
  lv_obj_t* volMinusLbl = lv_label_create(volMinusBtn);
  lv_label_set_text(volMinusLbl, LV_SYMBOL_MINUS);
  lv_obj_center(volMinusLbl);

  volumeSlider_ = lv_slider_create(displayTab);
  lv_obj_set_size(volumeSlider_, 310, 16);
  lv_obj_set_pos(volumeSlider_, 76, 110);
  lv_slider_set_range(volumeSlider_, 0, 100);
  lv_slider_set_value(volumeSlider_, settings_->volume, LV_ANIM_OFF);
  lv_obj_add_event_cb(volumeSlider_, volumeEvent, LV_EVENT_ALL, this);

  lv_obj_t* volPlusBtn = lv_btn_create(displayTab);
  lv_obj_set_size(volPlusBtn, 52, 36);
  lv_obj_set_pos(volPlusBtn, 402, 100);
  lv_obj_set_style_bg_color(volPlusBtn, lv_color_hex(0x20A765), 0);
  lv_obj_set_style_radius(volPlusBtn, 6, 0);
  lv_obj_add_event_cb(volPlusBtn, volumeStepEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<intptr_t>(+10)));
  lv_obj_t* volPlusLbl = lv_label_create(volPlusBtn);
  lv_label_set_text(volPlusLbl, LV_SYMBOL_PLUS);
  lv_obj_center(volPlusLbl);

  // ---- Screen Rotation (0° Normal / 180° Upside-Down Mounting) ----
  makeLabel(displayTab, "ໝູນໜ້າຈໍ (ກັບຫົວກ່ອງ)", 8, 144, &notosanslao_shaped_20);
  rotationValue_ = makeLabel(displayTab, settings_->screenFlipped ? "180°" : "0°", 394, 144, &notosanslao_shaped_20);

  rotateNormalBtn_ = lv_btn_create(displayTab);
  lv_obj_set_size(rotateNormalBtn_, 216, 42);
  lv_obj_set_pos(rotateNormalBtn_, 8, 174);
  lv_obj_set_style_radius(rotateNormalBtn_, 8, 0);
  lv_obj_add_event_cb(rotateNormalBtn_, screenRotationEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<uintptr_t>(0)));
  lv_obj_t* rotNormLbl = lv_label_create(rotateNormalBtn_);
  lv_label_set_text(rotNormLbl, shapeLaoText("ປົກກະຕິ (0°)").c_str());
  lv_obj_set_style_text_font(rotNormLbl, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(rotNormLbl, lv_color_hex(0xFFFFFF), 0);
  lv_obj_center(rotNormLbl);

  rotateFlipBtn_ = lv_btn_create(displayTab);
  lv_obj_set_size(rotateFlipBtn_, 216, 42);
  lv_obj_set_pos(rotateFlipBtn_, 238, 174);
  lv_obj_set_style_radius(rotateFlipBtn_, 8, 0);
  lv_obj_add_event_cb(rotateFlipBtn_, screenRotationEvent, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<uintptr_t>(1)));
  lv_obj_t* rotFlipLbl = lv_label_create(rotateFlipBtn_);
  lv_label_set_text(rotFlipLbl, shapeLaoText("ກັບຫົວ (180°)").c_str());
  lv_obj_set_style_text_font(rotFlipLbl, &notosanslao_shaped_20, 0);
  lv_obj_set_style_text_color(rotFlipLbl, lv_color_hex(0xFFFFFF), 0);
  lv_obj_center(rotFlipLbl);

  updateRotationUi();

  lv_obj_add_event_cb(wifiSsidInput_, textAreaEvent, LV_EVENT_FOCUSED, reinterpret_cast<void*>(0));
  lv_obj_add_event_cb(wifiPasswordInput_, textAreaEvent, LV_EVENT_FOCUSED, reinterpret_cast<void*>(0));
  lv_obj_add_event_cb(wifiSsid2Input_, textAreaEvent, LV_EVENT_FOCUSED, reinterpret_cast<void*>(0));
  lv_obj_add_event_cb(wifiPassword2Input_, textAreaEvent, LV_EVENT_FOCUSED, reinterpret_cast<void*>(0));
  lv_obj_add_event_cb(pinInput_, textAreaEvent, LV_EVENT_FOCUSED, reinterpret_cast<void*>(1));
  lv_obj_add_event_cb(terminalInput_, textAreaEvent, LV_EVENT_FOCUSED, reinterpret_cast<void*>(0));
  if (mqttHostInput_) lv_obj_add_event_cb(mqttHostInput_, textAreaEvent, LV_EVENT_FOCUSED, reinterpret_cast<void*>(0));
  if (mqttPortInput_) lv_obj_add_event_cb(mqttPortInput_, textAreaEvent, LV_EVENT_FOCUSED, reinterpret_cast<void*>(1));
  if (mqttUserInput_) lv_obj_add_event_cb(mqttUserInput_, textAreaEvent, LV_EVENT_FOCUSED, reinterpret_cast<void*>(0));
  if (mqttPassInput_) lv_obj_add_event_cb(mqttPassInput_, textAreaEvent, LV_EVENT_FOCUSED, reinterpret_cast<void*>(0));

  keyboard_ = lv_keyboard_create(settingsPage_.native());
  lv_obj_set_size(keyboard_, 480, 176);
  lv_obj_align(keyboard_, LV_ALIGN_BOTTOM_MID, 0, 0);
  lv_obj_add_event_cb(keyboard_, keyboardEvent, LV_EVENT_READY, this);
  lv_obj_add_event_cb(keyboard_, keyboardEvent, LV_EVENT_CANCEL, this);
  lv_obj_add_flag(keyboard_, LV_OBJ_FLAG_HIDDEN);

  keyboardPreviewCont_ = lv_obj_create(settingsPage_.native());
  lv_obj_set_size(keyboardPreviewCont_, 470, 48);
  lv_obj_set_pos(keyboardPreviewCont_, 5, 92);
  lv_obj_set_style_bg_color(keyboardPreviewCont_, lv_color_hex(0x1B2A38), 0);
  lv_obj_set_style_border_color(keyboardPreviewCont_, lv_color_hex(0x20A765), 0);
  lv_obj_set_style_border_width(keyboardPreviewCont_, 2, 0);
  lv_obj_set_style_radius(keyboardPreviewCont_, 6, 0);
  lv_obj_set_style_pad_all(keyboardPreviewCont_, 4, 0);
  lv_obj_clear_flag(keyboardPreviewCont_, LV_OBJ_FLAG_SCROLLABLE);

  keyboardPreviewInput_ = lv_textarea_create(keyboardPreviewCont_);
  lv_obj_set_size(keyboardPreviewInput_, 458, 36);
  lv_obj_set_pos(keyboardPreviewInput_, 2, 2);
  lv_textarea_set_one_line(keyboardPreviewInput_, true);
  lv_obj_set_style_text_font(keyboardPreviewInput_, &lv_font_montserrat_14, 0);
  lv_obj_add_flag(keyboardPreviewCont_, LV_OBJ_FLAG_HIDDEN);

  // Dimmed Backdrop for Save Confirmation Modal
  saveBackdrop_ = lv_obj_create(settingsPage_.native());
  lv_obj_set_size(saveBackdrop_, 480, 320);
  lv_obj_set_pos(saveBackdrop_, 0, 0);
  lv_obj_set_style_radius(saveBackdrop_, 0, 0);
  lv_obj_set_style_bg_color(saveBackdrop_, lv_color_hex(0x06101A), 0);
  lv_obj_set_style_bg_opa(saveBackdrop_, LV_OPA_50, 0);
  lv_obj_set_style_border_width(saveBackdrop_, 0, 0);
  lv_obj_clear_flag(saveBackdrop_, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(saveBackdrop_, LV_OBJ_FLAG_HIDDEN);

  // Save Confirmation Modal
  saveModal_ = lv_obj_create(settingsPage_.native());
  lv_obj_set_size(saveModal_, 328, 168);
  lv_obj_align(saveModal_, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(saveModal_, lv_color_hex(0x162536), 0);
  lv_obj_set_style_bg_grad_color(saveModal_, lv_color_hex(0x0D1722), 0);
  lv_obj_set_style_bg_grad_dir(saveModal_, LV_GRAD_DIR_VER, 0);
  lv_obj_set_style_border_color(saveModal_, lv_color_hex(0x12B76A), 0);
  lv_obj_set_style_border_width(saveModal_, 2, 0);
  lv_obj_set_style_radius(saveModal_, 16, 0);
  lv_obj_set_style_shadow_width(saveModal_, 30, 0);
  lv_obj_set_style_shadow_color(saveModal_, lv_color_hex(0x000000), 0);
  lv_obj_set_style_shadow_opa(saveModal_, LV_OPA_80, 0);
  lv_obj_set_style_pad_all(saveModal_, 0, 0);
  lv_obj_clear_flag(saveModal_, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* saveAccent = lv_obj_create(saveModal_);
  lv_obj_set_size(saveAccent, 324, 5);
  lv_obj_align(saveAccent, LV_ALIGN_TOP_MID, 0, 0);
  lv_obj_set_style_radius(saveAccent, 3, 0);
  lv_obj_set_style_bg_color(saveAccent, lv_color_hex(0x12B76A), 0);
  lv_obj_set_style_border_width(saveAccent, 0, 0);
  lv_obj_clear_flag(saveAccent, LV_OBJ_FLAG_SCROLLABLE);

  // Dual-ring modern emerald icon badge
  lv_obj_t* modalRing = lv_obj_create(saveModal_);
  lv_obj_set_size(modalRing, 58, 58);
  lv_obj_align(modalRing, LV_ALIGN_TOP_MID, 0, 12);
  lv_obj_set_style_radius(modalRing, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(modalRing, lv_color_hex(0x12B76A), 0);
  lv_obj_set_style_bg_opa(modalRing, LV_OPA_20, 0);
  lv_obj_set_style_border_width(modalRing, 2, 0);
  lv_obj_set_style_border_color(modalRing, lv_color_hex(0x12B76A), 0);
  lv_obj_set_style_pad_all(modalRing, 0, 0);
  lv_obj_clear_flag(modalRing, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* modalBadge = lv_obj_create(modalRing);
  lv_obj_set_size(modalBadge, 42, 42);
  lv_obj_center(modalBadge);
  lv_obj_set_style_radius(modalBadge, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(modalBadge, lv_color_hex(0x12B76A), 0);
  lv_obj_set_style_border_width(modalBadge, 0, 0);
  lv_obj_set_style_pad_all(modalBadge, 0, 0);
  lv_obj_clear_flag(modalBadge, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* modalIcon = lv_label_create(modalBadge);
  lv_label_set_text(modalIcon, LV_SYMBOL_OK);
  lv_obj_set_style_text_color(modalIcon, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_text_font(modalIcon, &lv_font_montserrat_28, 0);
  lv_obj_center(modalIcon);

  lv_obj_t* modalTitle = lv_label_create(saveModal_);
  lv_label_set_text(modalTitle, shapeLaoText("ບັນທຶກການຕັ້ງຄ່າສຳເລັດ").c_str());
  lv_obj_set_style_text_color(modalTitle, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_text_font(modalTitle, &notosanslao_shaped_20, 0);
  lv_obj_align(modalTitle, LV_ALIGN_TOP_MID, 0, 76);

  lv_obj_t* modalSub = lv_label_create(saveModal_);
  lv_label_set_text(modalSub, "Settings Saved Successfully");
  lv_obj_set_style_text_color(modalSub, lv_color_hex(0x52D3A5), 0);
  lv_obj_set_style_text_font(modalSub, &lv_font_montserrat_14, 0);
  lv_obj_align(modalSub, LV_ALIGN_TOP_MID, 0, 110);

  saveModalBar_ = lv_bar_create(saveModal_);
  lv_obj_set_size(saveModalBar_, 260, 6);
  lv_obj_align(saveModalBar_, LV_ALIGN_BOTTOM_MID, 0, -12);
  lv_bar_set_range(saveModalBar_, 0, 100);
  lv_bar_set_value(saveModalBar_, 100, LV_ANIM_OFF);
  lv_obj_set_style_bg_color(saveModalBar_, lv_color_hex(0x22384D), LV_PART_MAIN);
  lv_obj_set_style_bg_color(saveModalBar_, lv_color_hex(0x12B76A), LV_PART_INDICATOR);
  lv_obj_set_style_radius(saveModalBar_, 3, LV_PART_MAIN);
  lv_obj_set_style_radius(saveModalBar_, 3, LV_PART_INDICATOR);

  lv_obj_add_flag(saveModal_, LV_OBJ_FLAG_HIDDEN);
}

void WasherView::show(Page page) {
  Serial.printf("[UI] show page %u, heap=%u\n", static_cast<unsigned>(page), ESP.getFreeHeap());
  const Page prevPage = currentPage_;
  currentPage_ = page;
  pageEnteredAt_ = millis();

  if (page != Page::WifiScan && (scanningActive_ || wifiScanPendingStart_)) {
    scanningActive_ = false;
    wifiScanPendingStart_ = false;
    wifiScanStartRetries_ = 0;
    scanAbortRetries_ = 0;
    esp_wifi_scan_stop();
    WiFi.scanDelete();
  }

  Rect* pages[] = {&home_, &select_, &qr_, &payment_, &paymentSuccess_, &running_, &success_, &pause_, &pinPage_, &settingsPage_, &wifiScanPage_, &selectBank_};
  for (uint8_t i = 0; i < 12; ++i) pages[i]->hidden(i != static_cast<uint8_t>(page));

  if (page == Page::Payment && paymentCard_) {
    triggerPopupBounce(paymentCard_);
  } else if (page == Page::PaymentSuccess && paymentSuccessCard_) {
    triggerPopupBounce(paymentSuccessCard_);
    if (paymentSuccessArc_) lv_arc_set_value(paymentSuccessArc_, 0);
  }

  // Hide secretArea_ outside Home and Pause pages so it never intercepts clicks on Save button or others
  if (secretArea_) {
    if (page == Page::Home || page == Page::Pause) {
      lv_obj_clear_flag(secretArea_, LV_OBJ_FLAG_HIDDEN);
    } else {
      lv_obj_add_flag(secretArea_, LV_OBJ_FLAG_HIDDEN);
    }
  }

  // Show top-right WiFi & Internet globe icons ONLY on Page::Home
  const bool hideTopIcons = (page != Page::Home);
  if (wifiCont_) {
    if (hideTopIcons) lv_obj_add_flag(wifiCont_, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_clear_flag(wifiCont_, LV_OBJ_FLAG_HIDDEN);
  }
  if (netGlobe_) {
    if (hideTopIcons) lv_obj_add_flag(netGlobe_, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_clear_flag(netGlobe_, LV_OBJ_FLAG_HIDDEN);
  }

  if (page == Page::Home || page == Page::Select) {
    const uint32_t step = effectiveVendingStep();
    const uint32_t initAmt = (settings_ && settings_->vendingInitial > 0) ? settings_->vendingInitial : step;
    vendingAmount_ = initAmt;
    customAmount_ = initAmt;
    dryerMult_[0] = 1;
    dryerMult_[1] = 1;
  }
  if (page == Page::Home) {
    refreshPromoUi();
  }
  if (page == Page::Select) {
    refreshSelectModeLayout();
  }
  if (page == Page::Select || page == Page::SelectBank || page == Page::QrCode) {
    qrTimeoutSec_ = 0;
    setQrTimeoutSeconds((page == Page::QrCode ? config::QrScanTimeoutMs : config::PageTimeoutMs) / 1000U);
  }

  if (page == Page::Settings && prevPage != Page::WifiScan && settings_) {
    settings_->load();
    deviceMode_ = settings_->deviceMode;
    if (deviceMode_ == MODE_SINGLE_DRYER && selectedOptionTab_ >= 2) {
      selectedOptionTab_ = 0;
    }
    if (terminalInput_) lv_textarea_set_text(terminalInput_, settings_->terminalId.c_str());
    if (pinInput_) lv_textarea_set_text(pinInput_, settings_->settingsPin.c_str());
    if (wifiSsidInput_) lv_textarea_set_text(wifiSsidInput_, settings_->wifiSsid.c_str());
    if (wifiPasswordInput_) lv_textarea_set_text(wifiPasswordInput_, settings_->wifiPassword.c_str());
    if (wifiSsid2Input_) lv_textarea_set_text(wifiSsid2Input_, settings_->wifiSsid2.c_str());
    if (wifiPassword2Input_) lv_textarea_set_text(wifiPassword2Input_, settings_->wifiPassword2.c_str());
    if (wifiSwitch_[0]) {
      if (settings_->wifiEnabled1) lv_obj_add_state(wifiSwitch_[0], LV_STATE_CHECKED);
      else lv_obj_clear_state(wifiSwitch_[0], LV_STATE_CHECKED);
    }
    if (wifiSwitch_[1]) {
      if (settings_->wifiEnabled2) lv_obj_add_state(wifiSwitch_[1], LV_STATE_CHECKED);
      else lv_obj_clear_state(wifiSwitch_[1], LV_STATE_CHECKED);
    }
    if (brightnessSlider_) lv_slider_set_value(brightnessSlider_, settings_->brightness, LV_ANIM_OFF);
    if (brightnessValue_) lv_label_set_text_fmt(brightnessValue_, "%u", settings_->brightness);
    if (volumeSlider_) lv_slider_set_value(volumeSlider_, settings_->volume, LV_ANIM_OFF);
    if (volumeValue_) lv_label_set_text_fmt(volumeValue_, "%u%%", settings_->volume);
    refreshTimerTabUi();
    updateModeSelectorUi();
    updateOptionTabDisplay();
    updateRotationUi();
  }

  if (page != Page::Settings) {
    if (keyboard_) lv_obj_add_flag(keyboard_, LV_OBJ_FLAG_HIDDEN);
    if (keyboardPreviewCont_) lv_obj_add_flag(keyboardPreviewCont_, LV_OBJ_FLAG_HIDDEN);
    if (saveBackdrop_) lv_obj_add_flag(saveBackdrop_, LV_OBJ_FLAG_HIDDEN);
    if (saveModal_) lv_obj_add_flag(saveModal_, LV_OBJ_FLAG_HIDDEN);
    editingVendingValue_ = false;
    activeTargetTextArea_ = nullptr;
    if (prevPage == Page::Settings && page != Page::WifiScan && settings_) {
      settings_->load();
      washerui::App.brightness(settings_->brightness);
      washerui::App.volume(settings_->volume);
      washerui::App.rotation180(settings_->screenFlipped);
    }
  }
}

void WasherView::update() {
  const uint32_t now = millis();
  if (currentPage_ == Page::Home) {
    if (now >= imageSwapAt_) {
      imageSwapAt_ = now + 4000;
      alternateHomeImage_ = !alternateHomeImage_;
      homeImage_.source(alternateHomeImage_ ? &img_2 : &img_1);
    }
    if (now >= nextClockUpdateAt_ && homeClockLabel_) {
      nextClockUpdateAt_ = now + 1000;
      struct tm timeinfo{};
      time_t rawNow = time(nullptr);
      localtime_r(&rawNow, &timeinfo);
      if (timeinfo.tm_year >= 120) {
        char tbuf[16];
        snprintf(tbuf, sizeof(tbuf), "%02d:%02d", timeinfo.tm_hour, timeinfo.tm_min);
        lv_label_set_text(homeClockLabel_, tbuf);
      } else {
        lv_label_set_text(homeClockLabel_, "--:--");
      }
    }
  }
  if (settingsButtonHideAt_ && now >= settingsButtonHideAt_) {
    settingsButtonHideAt_ = 0;
    settingsButton_.hidden(true);
  }
  if (saveModalHideAt_) {
    if (now >= saveModalHideAt_) {
      saveModalHideAt_ = 0;
      if (saveBackdrop_) lv_obj_add_flag(saveBackdrop_, LV_OBJ_FLAG_HIDDEN);
      if (saveModal_) lv_obj_add_flag(saveModal_, LV_OBJ_FLAG_HIDDEN);
    } else if (saveModalBar_) {
      uint32_t rem = saveModalHideAt_ - now;
      uint8_t pct = (rem >= 1500) ? 100 : static_cast<uint8_t>((rem * 100U) / 1500U);
      lv_bar_set_value(saveModalBar_, pct, LV_ANIM_OFF);
    }
  }

  pollWifiScan(now);
  animateStatusPages(now);
}

void WasherView::animateStatusPages(uint32_t now) {
  if (now < nextAnimationAt_) return;
  nextAnimationAt_ = now + 25;

  const uint16_t rotation = static_cast<uint16_t>((now / 7U) % 360U);
  const int pulse16 = static_cast<int>((now / 22U) % 32U);
  const int wave = (pulse16 <= 16) ? pulse16 : (32 - pulse16); // 0..16..0 smooth triangle wave

  if (currentPage_ == Page::Running) {
    // 1. High-speed counter-rotating industrial drum rings
    if (runningDrum_) {
      lv_arc_set_rotation(runningDrum_, static_cast<uint16_t>((now / 4U) % 360U));
      lv_arc_set_angles(runningDrum_, 0, static_cast<uint16_t>(160 + wave * 5));
    }
    if (runningInnerRing_) {
      lv_arc_set_rotation(runningInnerRing_, static_cast<uint16_t>(360U - ((now / 5U) % 360U)));
    }
    // 2. Subtle industrial machine vibration (1px oscillation)
    if (runningMachine_) {
      const int vibX = ((now / 35U) % 2U == 0) ? 0 : 1;
      lv_obj_set_pos(runningMachine_, 12 + vibX, 14);
    }
    // 3. Sloshing dual water waves inside glass window
    const int slosh = (wave - 8); // -8 .. +8
    if (runningWaterWave1_) {
      lv_obj_set_pos(runningWaterWave1_, -12 + slosh, 70 + (slosh / 2));
    }
    if (runningWaterWave2_) {
      lv_obj_set_pos(runningWaterWave2_, -12 - slosh, 64 - (slosh / 2));
    }
    // 4. 3 Tumbling Laundry items / Lifter Paddles revolving around drum center (66, 66)
    static const int8_t cos12[12] = {100, 86, 50, 0, -50, -86, -100, -86, -50, 0, 50, 86};
    static const int8_t sin12[12] = {0, 50, 86, 100, 86, 50, 0, -50, -86, -100, -86, -50};
    for (uint8_t p = 0; p < 3; ++p) {
      if (!runningPaddles_[p]) continue;
      const uint8_t step = static_cast<uint8_t>(((now / 65U) + p * 4U) % 12U);
      const int px = 66 + (cos12[step] * 32) / 100 - 12;
      const int py = 66 + (sin12[step] * 32) / 100 - 12;
      lv_obj_set_pos(runningPaddles_[p], px, py);
    }
    // 5. 5 Rising Suds / Foam Bubbles inside glass porthole
    const int bX[5] = {24, 42, 62, 82, 98};
    for (uint8_t i = 0; i < 5; ++i) {
      if (!runningBubbles_[i]) continue;
      const int bubbleY = 110 - static_cast<int>(((now / (9U + i * 2U)) + i * 19U) % 82U);
      lv_obj_set_pos(runningBubbles_[i], bX[i], bubbleY);
    }
    // 6. Pulsing Industrial Status LED
    if (runningStatusLed_) {
      lv_obj_set_style_bg_opa(runningStatusLed_, static_cast<lv_opa_t>(135 + wave * 7), 0);
    }
  } else if (currentPage_ == Page::Payment) {
    lv_arc_set_rotation(paymentDrum_, rotation);
    if (paymentHalo_) {
      const int hSz = 104 + wave;
      lv_obj_set_size(paymentHalo_, hSz, hSz);
      lv_obj_align(paymentHalo_, LV_ALIGN_TOP_MID, 0, 26 - (wave / 2));
    }
    // Animate 3 gold coins flying into the spinning washer drum
    const int startX[3] = {36, 78, 294};
    const int startY[3] = {42, 14, 42};
    const int targetX = 166;
    const int targetY = 82;
    for (uint8_t i = 0; i < 3; ++i) {
      if (!creditDots_[i]) continue;
      uint32_t phase = (now + i * 380U) % 1140U;
      if (phase < 950U) {
        lv_obj_clear_flag(creditDots_[i], LV_OBJ_FLAG_HIDDEN);
        int x = startX[i] + static_cast<int>(((targetX - startX[i]) * static_cast<int32_t>(phase)) / 950);
        int linearY = startY[i] + static_cast<int>(((targetY - startY[i]) * static_cast<int32_t>(phase)) / 950);
        // Parabolic upward toss arc
        int arcLift = static_cast<int>((phase * (950U - phase)) / 9000U);
        lv_obj_set_pos(creditDots_[i], x, linearY - arcLift);
      } else {
        lv_obj_add_flag(creditDots_[i], LV_OBJ_FLAG_HIDDEN);
      }
    }
  } else if (currentPage_ == Page::PaymentSuccess) {
    const uint32_t elapsed = now - pageEnteredAt_;
    // 1. Sweeping Outer Emerald Ring (0 -> 360 deg in 500ms)
    if (paymentSuccessArc_) {
      const uint16_t arcVal = (elapsed >= 500U) ? 360U : static_cast<uint16_t>((elapsed * 360U) / 500U);
      lv_arc_set_value(paymentSuccessArc_, arcVal);
    }
    // 2. Bouncing Central Emerald Badge (38px -> 108px -> 98px)
    if (paymentSuccessCircle_) {
      int cSz = 98;
      if (elapsed < 250U) {
        cSz = 38 + static_cast<int>((elapsed * 70U) / 250U);
      } else if (elapsed < 420U) {
        cSz = 108 - static_cast<int>(((elapsed - 250U) * 10U) / 170U);
      } else {
        cSz = 96 + (wave / 4); // Gentle breathing after bounce
      }
      lv_obj_set_size(paymentSuccessCircle_, cSz, cSz);
      lv_obj_set_pos(paymentSuccessCircle_, 178 - cSz / 2, 88 - cSz / 2);
    }
    // 3. Expanding Ripple Halo
    if (paymentSuccessHalo_) {
      const uint32_t rPhase = elapsed % 900U;
      const int haloSz = 98 + static_cast<int>((rPhase * 58U) / 900U);
      const lv_opa_t borderOpa = static_cast<lv_opa_t>(200U - (rPhase * 175U) / 900U);
      lv_obj_set_size(paymentSuccessHalo_, haloSz, haloSz);
      lv_obj_set_pos(paymentSuccessHalo_, 178 - haloSz / 2, 88 - haloSz / 2);
      lv_obj_set_style_border_opa(paymentSuccessHalo_, borderOpa, 0);
      lv_obj_set_style_bg_opa(paymentSuccessHalo_, borderOpa / 2, 0);
    }
    // 4. 8 Confetti / Sparkle Burst Particles
    static const int8_t dx8[8] = {0, 71, 100, 71, 0, -71, -100, -71};
    static const int8_t dy8[8] = {-100, -71, 0, 71, 100, 71, 0, -71};
    for (uint8_t i = 0; i < 8; ++i) {
      if (!paymentSuccessSparks_[i]) continue;
      if (elapsed < 160U) {
        lv_obj_add_flag(paymentSuccessSparks_[i], LV_OBJ_FLAG_HIDDEN);
      } else {
        lv_obj_clear_flag(paymentSuccessSparks_[i], LV_OBJ_FLAG_HIDDEN);
        const uint32_t bTime = elapsed - 160U;
        int dist = (bTime < 420U)
                       ? (44 + static_cast<int>((bTime * 30U) / 420U))
                       : (72 + ((i % 2 == 0) ? (wave / 3) : -(wave / 3)));
        int sx = 178 + (dx8[i] * dist) / 100 - 5;
        int sy = 88 + (dy8[i] * dist) / 100 - 5;
        lv_obj_set_pos(paymentSuccessSparks_[i], sx, sy);
      }
    }
  } else if (currentPage_ == Page::Success) {
    lv_arc_set_rotation(successDrum_, rotation);
    if (successHalo_) {
      const int hSz = 82 + wave;
      lv_obj_set_size(successHalo_, hSz, hSz);
      lv_obj_align(successHalo_, LV_ALIGN_CENTER, 0, 0);
    }
    const int sparkX[4] = {120, 138, 336, 354};
    for (uint8_t i = 0; i < 4; ++i) {
      if (!successSparks_[i]) continue;
      const int sparkY = 195 - static_cast<int>(((now / (9U + i * 2U)) + i * 35U) % 140U);
      lv_obj_set_pos(successSparks_[i], sparkX[i], sparkY);
    }
  } else if (currentPage_ == Page::Pause) {
    // 1. Dual counter-rotating Warning (Crimson) & Caution (Amber) rings inside porthole
    if (pauseDrum_) {
      lv_arc_set_rotation(pauseDrum_, static_cast<uint16_t>((now / 8U) % 360U));
      lv_arc_set_angles(pauseDrum_, 0, static_cast<uint16_t>(160 + wave * 4));
    }
    if (pauseInnerRing_) {
      lv_arc_set_rotation(pauseInnerRing_, static_cast<uint16_t>(360U - ((now / 7U) % 360U)));
    }
    // 2. Expanding crimson ripple halo behind the warning badge
    if (pauseHalo_) {
      const uint32_t rPhase = now % 1100U;
      const int hSz = 70 + static_cast<int>((rPhase * 52U) / 1100U);
      const lv_opa_t opa = static_cast<lv_opa_t>(180U - (rPhase * 155U) / 1100U);
      lv_obj_set_size(pauseHalo_, hSz, hSz);
      lv_obj_align(pauseHalo_, LV_ALIGN_CENTER, 0, 0);
      lv_obj_set_style_border_opa(pauseHalo_, opa, 0);
      lv_obj_set_style_bg_opa(pauseHalo_, opa / 2, 0);
    }
    // 3. Breathing central warning shield badge
    if (pauseCircle_) {
      const int cSz = 64 + (wave / 2);
      lv_obj_set_size(pauseCircle_, cSz, cSz);
      lv_obj_align(pauseCircle_, LV_ALIGN_CENTER, 0, 0);
    }
    // 4. Flashing status LED on top industrial panel + pulsing console border
    if (pauseStatusLed_) {
      lv_obj_set_style_bg_opa(pauseStatusLed_, static_cast<lv_opa_t>(80 + wave * 10), 0);
    }
    if (pauseConsole_) {
      lv_obj_set_style_border_opa(pauseConsole_, static_cast<lv_opa_t>(140 + wave * 7), 0);
    }
    // 5. 4 Sweeping Radar / Signal Search bars on the digital screen
    const uint8_t activeBar = static_cast<uint8_t>((now / 260U) % 4U);
    for (uint8_t d = 0; d < 4; ++d) {
      if (!pauseRadarDots_[d]) continue;
      const bool isLit = (d == activeBar);
      lv_obj_set_style_bg_color(pauseRadarDots_[d], lv_color_hex(isLit ? 0xEF4444 : 0xF59E0B), 0);
      lv_obj_set_style_bg_opa(pauseRadarDots_[d], isLit ? LV_OPA_COVER : LV_OPA_30, 0);
    }
  } else if (currentPage_ == Page::QrCode && !qrCodeLoaded_) {
    uint32_t elapsed = now - qrAnimationStartedAt_;
    if (qrCodeReceived_ && elapsed >= 2000) {
      revealQrCode();
    } else {
      // 1) Dual counter-rotating spinner rings + breathing arc sweep
      if (qrLoadingArc_) {
        lv_arc_set_rotation(qrLoadingArc_, static_cast<uint16_t>((now / 5U) % 360U));
        lv_arc_set_angles(qrLoadingArc_, 0, static_cast<uint16_t>(90 + wave * 12));
      }
      if (qrLoadingInnerArc_) {
        lv_arc_set_rotation(qrLoadingInnerArc_, static_cast<uint16_t>(360U - ((now / 6U) % 360U)));
      }
      // 2) Breathing soft halo
      if (qrLoadingHalo_) {
        const int hSz = 122 + wave;
        lv_obj_set_size(qrLoadingHalo_, hSz, hSz);
        lv_obj_align(qrLoadingHalo_, LV_ALIGN_CENTER, 0, -16);
      }
      // 3) Smooth sweeping laser scan line inside the mini QR viewfinder (y = 6 .. 46)
      if (qrScanLaser_) {
        const uint32_t scanPhase = (now / 14U) % 80U;
        const int laserY = 6 + static_cast<int>(scanPhase <= 40U ? scanPhase : (80U - scanPhase));
        lv_obj_set_pos(qrScanLaser_, 4, laserY);
      }
      // 4) Rising water/theme bubbles on left and right sides of the card
      const int bx[4] = {14, 28, 172, 184};
      for (uint8_t b = 0; b < 4; ++b) {
        if (!qrLoadingBubbles_[b]) continue;
        const int by = 158 - static_cast<int>(((now / (11U + b * 2U)) + b * 32U) % 130U);
        lv_obj_set_pos(qrLoadingBubbles_[b], bx[b], by);
      }
    }
  }

  // Waiting dots animation (changes every 500ms)
  static uint32_t lastDotUpdate = 0;
  static uint8_t dotCount = 4;
  if (now - lastDotUpdate >= 500) {
    lastDotUpdate = now;
    dotCount = (dotCount % 4) + 1; // Cycle through 1, 2, 3, 4 dots

    char dots[5] = "";
    for (uint8_t d = 0; d < dotCount; ++d) {
      dots[d] = '.';
    }

    char buf[128];
    if (currentPage_ == Page::Payment) {
      snprintf(buf, sizeof(buf), "ກຳລັງເຕີມເຄຣດິດເຂົ້າເຄື່ອງ\nກະລຸນາລໍຖ້າ%s", dots);
      paymentText_.text(buf);
    } else if (currentPage_ == Page::Running) {
      snprintf(buf, sizeof(buf), "ເຄື່ອງຊັກກຳລັງເຮັດວຽກ\nກະລຸນາລໍຖ້າ%s", dots);
      runningText_.text(buf);
    } else if (currentPage_ == Page::QrCode && !qrCodeLoaded_) {
      snprintf(buf, sizeof(buf), "ກຳລັງໂຫຼດ%s", dots);
      qrLoadingLabel_.text(buf);
    }
  }
}

String WasherView::numberFormat(uint32_t value) const {
  String source(value);
  for (int i = source.length() - 3; i > 0; i -= 3) source = source.substring(0, i) + "," + source.substring(i);
  return source;
}

void WasherView::setPrice(uint8_t option, uint32_t price) {
  if (option < 1 || option > 4) return;
  prices_[option - 1] = price;
  if (option <= 3) {
    refreshWasherPriceCard(option - 1);
  }
  if (deviceMode_ == MODE_DRYER) {
    refreshDryerCabinetUi(0, true);
    refreshDryerCabinetUi(1, true);
  } else if (deviceMode_ == MODE_SINGLE_DRYER) {
    refreshSingleDryerUi(true);
  }
  if (option == qrSelectedOption_) {
    if (currentPage_ == Page::QrCode) updateQrInfo(option);
    if (currentPage_ == Page::SelectBank) updateSelectBankInfo(option);
  }
}

void WasherView::setSelectBankOption(uint8_t option) {
  if (option < 1 || option > 4) return;
  qrSelectedOption_ = option;
  const uint32_t barColors[4] = {0x005CB3, 0xD68F00, 0xCC2900, 0x7C3AED};
  uint32_t barCol = barColors[option - 1];
  if (deviceMode_ == MODE_SINGLE_DRYER) {
    barCol = (option == 1) ? 0xB71C1C : 0xD97706;
  }
  if (selectBankBottomBar_) {
    lv_obj_set_style_bg_color(selectBankBottomBar_, lv_color_hex(barCol), 0);
  }
  updateSelectBankInfo(option);
}

void WasherView::updateSelectBankInfo(uint8_t option) {
  if (option < 1 || option > 4) return;
  uint32_t dispPrice = prices_[option - 1];
  uint32_t rawVendingAmt = (customAmount_ > 0) ? customAmount_ : vendingAmount_;
  if (deviceMode_ == MODE_VENDING) {
    dispPrice = promoState_.computeVendingPromoPrice(rawVendingAmt);
  } else if (deviceMode_ == MODE_DRYER) {
    dispPrice = (customAmount_ > 0) ? customAmount_ : ((prices_[option - 1] > 0) ? prices_[option - 1] : ((option <= 2) ? 30000 : 5000));
  } else if (deviceMode_ == MODE_SINGLE_DRYER) {
    dispPrice = (customAmount_ > 0) ? customAmount_ : ((prices_[option - 1] > 0) ? prices_[option - 1] : ((option == 1) ? 30000 : 5000));
  }
  String priceText = numberFormat(dispPrice) + " LAK";
  char buf[256];
  if (deviceMode_ == MODE_DRYER) {
    const String d1 = (settings_ && !settings_->dryerNo[0].isEmpty()) ? settings_->dryerNo[0] : "1";
    const String d2 = (settings_ && !settings_->dryerNo[1].isEmpty()) ? settings_->dryerNo[1] : "2";
    const uint8_t m = (option >= 3 && activeMultiplier_ >= 1) ? activeMultiplier_ : 1;
    const uint16_t baseMin = (settings_ && settings_->dryerDurationMinutes[option - 1] > 0)
                                 ? settings_->dryerDurationMinutes[option - 1]
                                 : ((option <= 2) ? 28 : 5);
    const uint16_t totalMin = (option >= 3) ? (baseMin * m) : baseMin;
    String dName;
    if (option == 1) dName = "ຕູ້ອົບເທິງ #" + d1 + " (ເລີ່ມ " + String(totalMin) + "m)";
    else if (option == 2) dName = "ຕູ້ອົບລຸ່ມ #" + d2 + " (ເລີ່ມ " + String(totalMin) + "m)";
    else if (option == 3) dName = "ຕູ້ອົບເທິງ #" + d1 + " (ຕໍ່ +" + String(totalMin) + "m)";
    else dName = "ຕູ້ອົບລຸ່ມ #" + d2 + " (ຕໍ່ +" + String(totalMin) + "m)";
    if (option >= 3 && m > 1) {
      snprintf(buf, sizeof(buf), "%s x%u | ລາຄາ: %s", dName.c_str(), static_cast<unsigned>(m), priceText.c_str());
    } else {
      snprintf(buf, sizeof(buf), "%s | ລາຄາ: %s", dName.c_str(), priceText.c_str());
    }
  } else if (deviceMode_ == MODE_SINGLE_DRYER) {
    const String d1 = (settings_ && !settings_->dryerNo[0].isEmpty()) ? settings_->dryerNo[0] : "1";
    const uint8_t m = (option == 2 && activeMultiplier_ >= 1) ? activeMultiplier_ : 1;
    const uint16_t baseMin = (option == 2)
                                 ? ((settings_ && settings_->singleDryerDurationMinutes[1] > 0) ? settings_->singleDryerDurationMinutes[1] : 5)
                                 : ((settings_ && settings_->singleDryerDurationMinutes[0] > 0) ? settings_->singleDryerDurationMinutes[0] : 28);
    const uint16_t totalMin = (option == 2) ? (baseMin * m) : baseMin;
    String dName = (option == 1)
                       ? ("ເຄື່ອງອົບດ່ຽວ #" + d1 + " (ເລີ່ມ " + String(totalMin) + "m)")
                       : ("ເຄື່ອງອົບດ່ຽວ #" + d1 + " (ຕໍ່ +" + String(totalMin) + "m)");
    if (option == 2 && m > 1) {
      snprintf(buf, sizeof(buf), "%s x%u | ລາຄາ: %s", dName.c_str(), static_cast<unsigned>(m), priceText.c_str());
    } else {
      snprintf(buf, sizeof(buf), "%s | ລາຄາ: %s", dName.c_str(), priceText.c_str());
    }
  } else if (deviceMode_ == MODE_VENDING) {
    if (dispPrice < rawVendingAmt) {
      String credText = numberFormat(rawVendingAmt);
      snprintf(buf, sizeof(buf), "ຊຳລະ: %s (ເຄຣດິດ %s)", priceText.c_str(), credText.c_str());
    } else {
      snprintf(buf, sizeof(buf), "ຊຳລະຄ່າສິນຄ້າ/ບໍລິການ | ລາຄາ: %s", priceText.c_str());
    }
  } else {
    const char* tempNames[4] = {"ນ້ຳເຢັນ COLD", "ນ້ຳອຸ່ນ WARM", "ນ້ຳຮ້ອນ HOT", "ພິເສດ EXTRA"};
    snprintf(buf, sizeof(buf), "ອຸນຫະພູມ: %s | ລາຄາ/Price: %s",
             tempNames[option - 1], priceText.c_str());
  }
  selectBankInfoLabel_.text(buf);
}

void WasherView::setSelectedBank(const char* bankCode) {
  if (!qrLapnetImg_) return;
  if (!bankCode || strcmp(bankCode, "lapnet") == 0) {
    lv_img_set_src(qrLapnetImg_, &img_lapnet);
    lv_obj_align(qrLapnetImg_, LV_ALIGN_CENTER, 0, 0);
    if (qrLapnetTitle_) lv_obj_add_flag(qrLapnetTitle_, LV_OBJ_FLAG_HIDDEN);
    return;
  }
  struct BankMeta {
    const char* code;
    const char* label;
    uint32_t color;
    const lv_img_dsc_t* icon76;
  };
  static const BankMeta kMeta[6] = {
    {"bcel",    "BCEL OnePay", 0xE11D48, &img_bank_bcel_76},
    {"jdb",     "JDB Yes Pay", 0x0284C7, &img_bank_jdb_76},
    {"ldb",     "LDB Trust",   0x2563EB, &img_bank_ldb_76},
    {"ib",      "IB Cool",     0x7C3AED, &img_bank_ib_76},
    {"stb",     "ST Bank",     0x059669, &img_bank_stb_76},
    {"m-money", "M-MoneyX",    0xEA580C, &img_bank_mmoney_76},
  };
  for (uint8_t i = 0; i < 6; ++i) {
    if (strcmp(bankCode, kMeta[i].code) == 0) {
      lv_img_set_src(qrLapnetImg_, kMeta[i].icon76);
      lv_obj_align(qrLapnetImg_, LV_ALIGN_TOP_MID, 0, 12);
      if (qrLapnetTitle_) {
        lv_label_set_text(qrLapnetTitle_, kMeta[i].label);
        lv_obj_set_style_text_color(qrLapnetTitle_, lv_color_hex(kMeta[i].color), 0);
        lv_obj_clear_flag(qrLapnetTitle_, LV_OBJ_FLAG_HIDDEN);
      }
      return;
    }
  }
}

void WasherView::setQrOption(uint8_t option) {
  if (option < 1 || option > 4) return;
  qrSelectedOption_ = option;

  const uint32_t barColors[4] = {0x005CB3, 0xD68F00, 0xCC2900, 0x7C3AED}; // Solid Cold, Warm, Hot, Extra colors
  const uint32_t mainColors[4] = {0x1A8CFF, 0xF09B0A, 0xFF5522, 0x8B5CF6};
  const uint32_t subColors[4] = {0x38BDF8, 0xFBBF24, 0xFB923C, 0xA78BFA};
  const uint32_t haloColors[4] = {0xE0F2FE, 0xFEF3C7, 0xFFEDD5, 0xEDE9FE};
  uint8_t idx = option - 1;
  uint32_t barCol = barColors[idx];
  uint32_t mainCol = mainColors[idx];
  uint32_t subCol = subColors[idx];
  uint32_t haloCol = haloColors[idx];
  if (deviceMode_ == MODE_SINGLE_DRYER) {
    barCol = (option == 1) ? 0xB71C1C : 0xD97706;
    mainCol = (option == 1) ? 0xD32F2F : 0xF59E0B;
    subCol = (option == 1) ? 0xFB7185 : 0xFBBF24;
    haloCol = (option == 1) ? 0xFEE2E2 : 0xFEF3C7;
  }

  if (qrBottomBar_) {
    lv_obj_set_style_bg_color(qrBottomBar_, lv_color_hex(barCol), 0);
  }
  if (qrLoadingBox_) {
    lv_obj_set_style_border_color(qrLoadingBox_, lv_color_hex(mainCol), 0);
  }
  if (qrCard_) {
    lv_obj_set_style_border_color(qrCard_, lv_color_hex(mainCol), 0);
  }
  if (qrLoadingHalo_) {
    lv_obj_set_style_bg_color(qrLoadingHalo_, lv_color_hex(haloCol), 0);
  }
  if (qrLoadingArc_) {
    lv_obj_set_style_arc_color(qrLoadingArc_, lv_color_hex(mainCol), LV_PART_INDICATOR);
  }
  if (qrLoadingInnerArc_) {
    lv_obj_set_style_arc_color(qrLoadingInnerArc_, lv_color_hex(subCol), LV_PART_INDICATOR);
  }
  if (qrScannerBox_) {
    lv_obj_set_style_border_color(qrScannerBox_, lv_color_hex(mainCol), 0);
  }
  if (qrFinderBlocks_[3]) {
    lv_obj_set_style_bg_color(qrFinderBlocks_[3], lv_color_hex(mainCol), 0);
  }
  if (qrScanLaser_) {
    lv_obj_set_style_bg_color(qrScanLaser_, lv_color_hex(subCol), 0);
    lv_obj_set_style_shadow_color(qrScanLaser_, lv_color_hex(subCol), 0);
  }
  for (uint8_t b = 0; b < 4; ++b) {
    if (qrLoadingBubbles_[b]) {
      lv_obj_set_style_bg_color(qrLoadingBubbles_[b], lv_color_hex(mainCol), 0);
    }
  }
  if (qrTimeoutCard_) {
    lv_obj_set_style_border_color(qrTimeoutCard_, lv_color_hex(mainCol), 0);
  }
  if (qrLapnetCard_) {
    lv_obj_set_style_border_color(qrLapnetCard_, lv_color_hex(mainCol), 0);
    lv_obj_clear_flag(qrLapnetCard_, LV_OBJ_FLAG_HIDDEN);
    triggerPopupBounce(qrLapnetCard_);
  }
  if (qrTimeoutArc_) {
    lv_obj_set_style_arc_color(qrTimeoutArc_, lv_color_hex(mainCol), LV_PART_INDICATOR);
  }

  updateQrInfo(option);

  // Reset QR loading state
  qrCodeLoaded_ = false;
  qrCodeReceived_ = false;
  qrPendingPayload_ = "";
  qrAnimationStartedAt_ = millis();
  if (qrCard_) lv_obj_add_flag(qrCard_, LV_OBJ_FLAG_HIDDEN);
  if (qrTimeoutCard_) lv_obj_add_flag(qrTimeoutCard_, LV_OBJ_FLAG_HIDDEN);
  if (qrLoadingBox_) {
    lv_obj_clear_flag(qrLoadingBox_, LV_OBJ_FLAG_HIDDEN);
    triggerPopupBounce(qrLoadingBox_);
  }
  if (qrCode_) {
    const char* waiting = "WAITING_FOR_PAYMENT";
    lv_qrcode_update(qrCode_, waiting, strlen(waiting));
  }
}

void WasherView::updateQrInfo(uint8_t option) {
  if (option < 1 || option > 4) return;
  uint32_t dispPrice = prices_[option - 1];
  uint32_t origTotal = 0;
  uint32_t rawVendingAmt = (customAmount_ > 0) ? customAmount_ : vendingAmount_;

  if (deviceMode_ == MODE_VENDING) {
    dispPrice = promoState_.computeVendingPromoPrice(rawVendingAmt);
    if (promoState_.active && dispPrice < rawVendingAmt) {
      origTotal = rawVendingAmt;
    }
  } else if (deviceMode_ == MODE_DRYER) {
    const uint32_t unitFallback = (option <= 2) ? 30000 : 5000;
    const uint32_t effUnit = prices_[option - 1] > 0 ? prices_[option - 1] : unitFallback;
    const uint8_t mult = (option >= 3 && activeMultiplier_ >= 1) ? activeMultiplier_ : 1;
    dispPrice = (customAmount_ > 0) ? customAmount_ : (effUnit * mult);
    uint32_t origUnit = 0;
    if (hasSlotPromoDiscount(promoState_, option - 1, effUnit, &origUnit)) {
      origTotal = origUnit * mult;
    }
  } else if (deviceMode_ == MODE_SINGLE_DRYER) {
    const uint32_t unitFallback = (option == 1) ? 30000 : 5000;
    const uint32_t effUnit = prices_[option - 1] > 0 ? prices_[option - 1] : unitFallback;
    const uint8_t mult = (option == 2 && activeMultiplier_ >= 1) ? activeMultiplier_ : 1;
    dispPrice = (customAmount_ > 0) ? customAmount_ : (effUnit * mult);
    uint32_t origUnit = 0;
    if (hasSlotPromoDiscount(promoState_, option - 1, effUnit, &origUnit)) {
      origTotal = origUnit * mult;
    }
  } else {
    dispPrice = prices_[option - 1];
    uint32_t origUnit = 0;
    if (hasSlotPromoDiscount(promoState_, option - 1, dispPrice, &origUnit)) {
      origTotal = origUnit;
    }
  }

  String priceText = numberFormat(dispPrice) + " LAK";
  char buf[256];
  if (deviceMode_ == MODE_DRYER) {
    const String d1 = (settings_ && !settings_->dryerNo[0].isEmpty()) ? settings_->dryerNo[0] : "1";
    const String d2 = (settings_ && !settings_->dryerNo[1].isEmpty()) ? settings_->dryerNo[1] : "2";
    const uint8_t m = (option >= 3 && activeMultiplier_ >= 1) ? activeMultiplier_ : 1;
    const uint16_t baseMin = (settings_ && settings_->dryerDurationMinutes[option - 1] > 0)
                                 ? settings_->dryerDurationMinutes[option - 1]
                                 : ((option <= 2) ? 28 : 5);
    const uint16_t totalMin = (option >= 3) ? (baseMin * m) : baseMin;
    String dName;
    if (option == 1) dName = "ຕູ້ອົບເທິງ #" + d1 + " (ເລີ່ມ " + String(totalMin) + "m)";
    else if (option == 2) dName = "ຕູ້ອົບລຸ່ມ #" + d2 + " (ເລີ່ມ " + String(totalMin) + "m)";
    else if (option == 3) dName = "ຕູ້ອົບເທິງ #" + d1 + " (ຕໍ່ +" + String(totalMin) + "m)";
    else dName = "ຕູ້ອົບລຸ່ມ #" + d2 + " (ຕໍ່ +" + String(totalMin) + "m)";
    if (option >= 3 && m > 1) {
      snprintf(buf, sizeof(buf), "%s x%u | ລາຄາ: %s", dName.c_str(), static_cast<unsigned>(m), priceText.c_str());
    } else {
      snprintf(buf, sizeof(buf), "%s | ລາຄາ: %s", dName.c_str(), priceText.c_str());
    }
  } else if (deviceMode_ == MODE_SINGLE_DRYER) {
    const String d1 = (settings_ && !settings_->dryerNo[0].isEmpty()) ? settings_->dryerNo[0] : "1";
    const uint8_t m = (option == 2 && activeMultiplier_ >= 1) ? activeMultiplier_ : 1;
    const uint16_t baseMin = (option == 2)
                                 ? ((settings_ && settings_->singleDryerDurationMinutes[1] > 0) ? settings_->singleDryerDurationMinutes[1] : 5)
                                 : ((settings_ && settings_->singleDryerDurationMinutes[0] > 0) ? settings_->singleDryerDurationMinutes[0] : 28);
    const uint16_t totalMin = (option == 2) ? (baseMin * m) : baseMin;
    String dName = (option == 1)
                       ? ("ເຄື່ອງອົບດ່ຽວ #" + d1 + " (ເລີ່ມ " + String(totalMin) + "m)")
                       : ("ເຄື່ອງອົບດ່ຽວ #" + d1 + " (ຕໍ່ +" + String(totalMin) + "m)");
    if (option == 2 && m > 1) {
      snprintf(buf, sizeof(buf), "%s x%u | ລາຄາ: %s", dName.c_str(), static_cast<unsigned>(m), priceText.c_str());
    } else {
      snprintf(buf, sizeof(buf), "%s | ລາຄາ: %s", dName.c_str(), priceText.c_str());
    }
  } else if (deviceMode_ == MODE_VENDING) {
    if (origTotal > dispPrice) {
      String credText = numberFormat(origTotal);
      snprintf(buf, sizeof(buf), "ຊຳລະ: %s (ເຄຣດິດ %s)", priceText.c_str(), credText.c_str());
    } else {
      snprintf(buf, sizeof(buf), "ຊຳລະຄ່າສິນຄ້າ/ບໍລິການ | ລາຄາ: %s", priceText.c_str());
    }
  } else {
    const char* tempNames[4] = {"ນ້ຳເຢັນ COLD", "ນ້ຳອຸ່ນ WARM", "ນ້ຳຮ້ອນ HOT", "ພິເສດ EXTRA"};
    snprintf(buf, sizeof(buf), "ອຸນຫະພູມ: %s | ລາຄາ/Price: %s",
             tempNames[option - 1], priceText.c_str());
  }
  qrInfoLabel_.text(buf);

  const bool hasDiscount = promoState_.active && origTotal > dispPrice;
  const bool isRoyalTheme = (promoState_.themeId == PROMO_THEME_ROYAL);
  if (qrPromoBadge_) {
    if (hasDiscount) {
      const PromoThemePalette& pal = getPromoThemePalette(promoState_.themeId);
      lv_obj_set_style_bg_color(qrPromoBadge_, lv_color_hex(isRoyalTheme ? 0x1E3A8A : pal.bg), 0);
      lv_obj_set_style_border_width(qrPromoBadge_, 2, 0);
      lv_obj_set_style_border_color(qrPromoBadge_, lv_color_hex(isRoyalTheme ? 0xFACC15 : pal.border), 0);
      if (qrPromoBadgeLabel_) {
        char badgeBuf[24];
        formatAsciiPromoBadge(promoState_, badgeBuf, sizeof(badgeBuf), true);
        String b(badgeBuf);
        String badgeDisp = b.startsWith("PROMO") ? b : ("PROMO " + b);
        if (badgeDisp.length() > 13) badgeDisp = b;
        lv_label_set_text(qrPromoBadgeLabel_, badgeDisp.c_str());
        lv_obj_set_style_text_color(qrPromoBadgeLabel_, lv_color_hex(isRoyalTheme ? 0xFDE047 : pal.text), 0);
      }
      lv_obj_clear_flag(qrPromoBadge_, LV_OBJ_FLAG_HIDDEN);
    } else {
      lv_obj_add_flag(qrPromoBadge_, LV_OBJ_FLAG_HIDDEN);
    }
  }
  if (qrPromoSavePill_) {
    if (hasDiscount) {
      const PromoThemePalette& pal = getPromoThemePalette(promoState_.themeId);
      lv_obj_set_style_bg_color(qrPromoSavePill_, lv_color_hex(isRoyalTheme ? 0x1D4ED8 : 0xFFFFFF), 0);
      lv_obj_set_style_border_color(qrPromoSavePill_, lv_color_hex(isRoyalTheme ? 0x93C5FD : pal.border), 0);
      if (qrPromoSaveLabel_) {
        String origStr = numberFormat(origTotal) + " LAK";
        lv_label_set_text(qrPromoSaveLabel_, origStr.c_str());
        lv_obj_set_style_text_color(qrPromoSaveLabel_, lv_color_hex(isRoyalTheme ? 0xFFFFFF : 0x64748B), 0);
      }
      lv_obj_clear_flag(qrPromoSavePill_, LV_OBJ_FLAG_HIDDEN);
    } else {
      lv_obj_add_flag(qrPromoSavePill_, LV_OBJ_FLAG_HIDDEN);
    }
  }
}

void WasherView::setQrCode(const String& payload) {
  if (!payload.isEmpty()) {
    qrPendingPayload_ = payload;
    qrCodeReceived_ = true;
    if (millis() - qrAnimationStartedAt_ >= 2000) {
      revealQrCode();
    }
  }
}

void WasherView::revealQrCode() {
  if (qrCode_ && !qrPendingPayload_.isEmpty()) {
    lv_qrcode_update(qrCode_, qrPendingPayload_.c_str(), qrPendingPayload_.length());
    qrCodeLoaded_ = true;
    if (qrLoadingBox_) lv_obj_add_flag(qrLoadingBox_, LV_OBJ_FLAG_HIDDEN);
    if (qrCard_) {
      lv_obj_clear_flag(qrCard_, LV_OBJ_FLAG_HIDDEN);
      lv_obj_move_foreground(laoQr_.native());
      triggerPopupBounce(qrCard_);
    }
    if (qrLapnetCard_) {
      lv_obj_clear_flag(qrLapnetCard_, LV_OBJ_FLAG_HIDDEN);
      triggerPopupBounce(qrLapnetCard_);
    }
    qrTimeoutSec_ = 0;
    setQrTimeoutSeconds(config::QrScanTimeoutMs / 1000U);
    if (qrTimeoutCard_) {
      lv_obj_clear_flag(qrTimeoutCard_, LV_OBJ_FLAG_HIDDEN);
      triggerPopupBounce(qrTimeoutCard_);
    }
  }
}

void WasherView::setQrTimeoutSeconds(uint32_t seconds) {
  if (qrTimeoutSec_ == seconds) return;
  qrTimeoutSec_ = seconds;
  const uint32_t pillBrd = (seconds <= 10U) ? 0xEF4444 : 0x38BDF8;
  const uint32_t pillTxt = (seconds <= 10U) ? 0xFF6B6B : 0xFBBF24;
  if (selectTimerPill_) {
    lv_obj_set_style_border_color(selectTimerPill_, lv_color_hex(pillBrd), 0);
  }
  if (selectTimerLabel_) {
    lv_label_set_text_fmt(selectTimerLabel_, "%lus", static_cast<unsigned long>(seconds));
    lv_obj_set_style_text_color(selectTimerLabel_, lv_color_hex(pillTxt), 0);
  }
  if (selectBankTimerPill_) {
    lv_obj_set_style_border_color(selectBankTimerPill_, lv_color_hex(pillBrd), 0);
  }
  if (selectBankTimerLabel_) {
    lv_label_set_text_fmt(selectBankTimerLabel_, "%lus", static_cast<unsigned long>(seconds));
    lv_obj_set_style_text_color(selectBankTimerLabel_, lv_color_hex(pillTxt), 0);
  }
  if (qrTimeoutArc_) {
    lv_arc_set_value(qrTimeoutArc_, seconds);
  }
  if (qrTimeoutValLabel_) {
    lv_label_set_text_fmt(qrTimeoutValLabel_, "%lus", static_cast<unsigned long>(seconds));
    lv_obj_set_style_text_color(qrTimeoutValLabel_, lv_color_hex(seconds <= 10U ? 0xE85D55 : 0x0B2239), 0);
  }
}

void WasherView::setCountdown(uint32_t seconds, uint8_t option) {
  char value[16];
  snprintf(value, sizeof(value), "%02lu:%02lu",
           static_cast<unsigned long>(seconds / 60), static_cast<unsigned long>(seconds % 60));
  countdownText_.text(value);

  if (option >= 1 && option <= 3) {
    if (runningActiveOption_ != option) {
      runningActiveOption_ = option;
      const char* modeTexts[3] = {
        "ໂໝດຊັກ: ນ້ຳເຢັນ COLD",
        "ໂໝດຊັກ: ນ້ຳອຸ່ນ WARM",
        "ໂໝດຊັກ: ນ້ຳຮ້ອນ HOT"
      };
      const uint32_t pillColors[3] = {0x0284C7, 0xD97706, 0xDC2626};
      const uint32_t borderColors[3] = {0x7DD3FC, 0xFDE68A, 0xFCA5A5};
      const uint32_t wave1Colors[3] = {0x0EA5E9, 0xF59E0B, 0xF97316};
      const uint32_t wave2Colors[3] = {0x0284C7, 0xD97706, 0xEA580C};
      const uint8_t idx = option - 1;
      if (runningTempPill_) {
        lv_obj_set_style_bg_color(runningTempPill_, lv_color_hex(pillColors[idx]), 0);
        lv_obj_set_style_border_color(runningTempPill_, lv_color_hex(borderColors[idx]), 0);
      }
      if (runningTempLabel_) {
        lv_label_set_text(runningTempLabel_, shapeLaoText(modeTexts[idx]).c_str());
      }
      if (runningDrum_) {
        lv_obj_set_style_arc_color(runningDrum_, lv_color_hex(wave1Colors[idx]), LV_PART_INDICATOR);
      }
      if (runningWaterWave1_) {
        lv_obj_set_style_bg_color(runningWaterWave1_, lv_color_hex(wave1Colors[idx]), 0);
      }
      if (runningWaterWave2_) {
        lv_obj_set_style_bg_color(runningWaterWave2_, lv_color_hex(wave2Colors[idx]), 0);
      }
    }
    if (runningProgressBar_ && settings_) {
      const uint32_t totalSec = static_cast<uint32_t>(settings_->durationMinutes[option - 1]) * 60U;
      if (totalSec > 0) {
        const uint32_t elapsedSec = (seconds <= totalSec) ? (totalSec - seconds) : 0U;
        const uint8_t pct = static_cast<uint8_t>((elapsedSec * 100U) / totalSec);
        lv_bar_set_value(runningProgressBar_, pct < 5 ? 5 : pct, LV_ANIM_OFF);
      }
    }
  }
}

void WasherView::setConnection(bool wifiConnected, bool mqttConnected, int rssi) {
  if (wifiConnected_ == wifiConnected && mqttConnected_ == mqttConnected && rssi_ == rssi) return;
  wifiConnected_ = wifiConnected;
  mqttConnected_ = mqttConnected;
  rssi_ = rssi;

  // Globe (netGlobe_) colors:
  // - Not connected to WiFi: white (0xFFFFFF)
  // - Connected with Internet (MQTT): vivid emerald green (0x12B76A)
  // - Connected but no Internet (MQTT disconnected): red (0xE85D55)
  uint32_t globeColor = 0xFFFFFF;
  if (wifiConnected) {
    globeColor = mqttConnected ? 0x12B76A : 0xE85D55;
  }

  if (netGlobe_) {
    lv_obj_set_style_border_color(netGlobe_, lv_color_hex(globeColor), 0);
    lv_obj_set_style_border_color(netGlobeVLine_, lv_color_hex(globeColor), 0);
    lv_obj_set_style_bg_color(netGlobeHLine_, lv_color_hex(globeColor), 0);
  }

  // WiFi arcs and dot coloring:
  // - Disconnected: all red
  // - Connected: vivid emerald green based on RSSI
  uint32_t wifiColor = wifiConnected ? 0x12B76A : 0xE85D55;
  
  int activeArcs = 0; // 0 means only dot is active, 1 = dot + Arc 1, 2 = dot + Arc 1 + 2, 3 = dot + Arc 1 + 2 + 3
  if (wifiConnected) {
    if (rssi >= -55) activeArcs = 3;
    else if (rssi >= -75) activeArcs = 2;
    else activeArcs = 1;
  }

  // Color the dot
  if (wifiDot_) {
    lv_obj_set_style_bg_color(wifiDot_, lv_color_hex(wifiColor), 0);
  }

  // Color the arcs
  for (uint8_t i = 0; i < 3; ++i) {
    if (wifiArcs_[i]) {
      if (wifiConnected) {
        // Active arcs are vivid green (0x12B76A), inactive are slate gray (0x7F8C8D)
        lv_obj_set_style_arc_color(wifiArcs_[i], lv_color_hex(i < activeArcs ? 0x12B76A : 0x7F8C8D), LV_PART_INDICATOR);
      } else {
        // Red when disconnected
        lv_obj_set_style_arc_color(wifiArcs_[i], lv_color_hex(0xE85D55), LV_PART_INDICATOR);
      }
    }
  }
  updateModeSelectorUi();
}

void WasherView::setWifiStatus(const String& status) {
  if (!wifiStatusLabel_) return;
  lv_label_set_text(wifiStatusLabel_, shapeLaoText(status.c_str()).c_str());
  if (status.startsWith("ເຊື່ອມຕໍ່:") || status.indexOf("ONLINE") >= 0) {
    lv_obj_set_style_text_color(wifiStatusLabel_, lv_color_hex(0x20A765), 0);
  } else if (status.startsWith("ກຳລັງເຊື່ອມຕໍ່") || status.indexOf("CONNECTING") >= 0) {
    lv_obj_set_style_text_color(wifiStatusLabel_, lv_color_hex(0xFFB020), 0);
  } else {
    lv_obj_set_style_text_color(wifiStatusLabel_, lv_color_hex(0xE85D55), 0);
  }
}

void WasherView::setWifiProfiles(const String& ssid1, const String& password1,
                                 const String& ssid2, const String& password2) {
  if (!wifiSsidInput_) return;
  lv_textarea_set_text(wifiSsidInput_, ssid1.c_str());
  lv_textarea_set_text(wifiPasswordInput_, password1.c_str());
  lv_textarea_set_text(wifiSsid2Input_, ssid2.c_str());
  lv_textarea_set_text(wifiPassword2Input_, password2.c_str());
}

void WasherView::setPauseText(const char* text) {
  pauseText_.text(shapeLaoText(text).c_str());
}

void WasherView::showResetPopup() {
  if (popupBackdrop_) {
    lv_obj_clear_flag(popupBackdrop_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(popupBackdrop_);
  }
  if (resetPopup_) {
    lv_obj_clear_flag(resetPopup_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(resetPopup_);
    triggerPopupBounce(resetPopup_);
  }
}

void WasherView::hideResetPopup() {
  if (resetPopup_) {
    lv_obj_add_flag(resetPopup_, LV_OBJ_FLAG_HIDDEN);
  }
  if (popupBackdrop_ && (!otaPopup_ || lv_obj_has_flag(otaPopup_, LV_OBJ_FLAG_HIDDEN))) {
    lv_obj_add_flag(popupBackdrop_, LV_OBJ_FLAG_HIDDEN);
  }
}

void WasherView::showOtaProgress(uint8_t percent, const char* message) {
  if (!otaPopup_) return;
  const bool wasHidden = lv_obj_has_flag(otaPopup_, LV_OBJ_FLAG_HIDDEN);
  if (popupBackdrop_) {
    lv_obj_clear_flag(popupBackdrop_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(popupBackdrop_);
  }
  lv_obj_clear_flag(otaPopup_, LV_OBJ_FLAG_HIDDEN);
  lv_obj_move_foreground(otaPopup_);
  if (wasHidden) {
    triggerPopupBounce(otaPopup_);
  }
  if (otaBar_) lv_bar_set_value(otaBar_, percent, LV_ANIM_ON);
  if (otaPercentLabel_) {
    char buf[16];
    snprintf(buf, sizeof(buf), "%u %%", percent);
    lv_label_set_text(otaPercentLabel_, buf);
  }
  if (otaMsgLabel_ && message) {
    lv_label_set_text(otaMsgLabel_, shapeLaoText(message).c_str());
  }
}

void WasherView::hideOtaProgress() {
  if (otaPopup_) {
    lv_obj_add_flag(otaPopup_, LV_OBJ_FLAG_HIDDEN);
  }
  if (popupBackdrop_ && (!resetPopup_ || lv_obj_has_flag(resetPopup_, LV_OBJ_FLAG_HIDDEN))) {
    lv_obj_add_flag(popupBackdrop_, LV_OBJ_FLAG_HIDDEN);
  }
}

void WasherView::optionClicked(Object&, void* context) {
  if (instance_ && instance_->listener_) instance_->listener_->beep(1);
  const uint8_t option = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(context));
  if (!instance_ || !instance_->listener_) return;
  if (!option) {
    instance_->listener_->onPricePageOpened();
  }
  else instance_->listener_->onOptionSelected(option);
}

void WasherView::homePromoBarClicked(lv_event_t*) {
  if (!instance_ || !instance_->listener_) return;
  instance_->listener_->beep(1);
  instance_->listener_->onPricePageOpened();
}

void WasherView::priceCardClicked(lv_event_t* event) {
  if (!instance_ || !instance_->listener_) return;
  instance_->listener_->beep(1);
  const uint8_t option = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  if (option >= 1 && option <= 3) {
    instance_->listener_->onOptionSelected(option);
  }
}

void WasherView::bankCardClicked(lv_event_t* event) {
  if (!instance_ || !instance_->listener_) return;
  instance_->listener_->beep(1);
  const char* bankCode = static_cast<const char*>(lv_event_get_user_data(event));
  if (bankCode && bankCode[0] != '\0') {
    instance_->listener_->onBankSelected(bankCode);
  }
}

void WasherView::backClicked(Object&, void*) {
  if (instance_ && instance_->listener_) instance_->listener_->beep(1);
  if (!instance_) return;
  if (instance_->currentPage_ == Page::Pin || instance_->currentPage_ == Page::Settings) instance_->show(Page::Home);
  else if (instance_->listener_) instance_->listener_->onBackRequested();
}

void WasherView::settingsClicked(Object&, void*) {
  if (instance_ && instance_->listener_) instance_->listener_->beep(1);
  if (instance_) instance_->openSettingsGate();
}

void WasherView::openSettingsGate() {
  enteredPin_ = "";
  pinDots_.text("_ _ _ _");
  const uint32_t now = millis();
  if (pinLockoutUntilMs_ != 0 && static_cast<int32_t>(pinLockoutUntilMs_ - now) > 0) {
    const uint32_t waitSec = (pinLockoutUntilMs_ - now + 999U) / 1000U;
    pinError_.text(shapeLaoText(("ກະລຸນາລໍຖ້າ " + String(waitSec) + " ວິນາທີ").c_str()).c_str());
  } else {
    pinLockoutUntilMs_ = 0;
    pinFailCount_ = 0;
    pinError_.text("");
  }
  settingsButton_.hidden(true);
  settingsButtonHideAt_ = 0;
  show(Page::Pin);
}

void WasherView::secretEvent(lv_event_t* event) {
  if (!instance_) return;
  const lv_event_code_t code = lv_event_get_code(event);
  if (code == LV_EVENT_PRESSED) instance_->secretPressedAt_ = millis();
  else if (code == LV_EVENT_PRESSING && instance_->secretPressedAt_ && millis() - instance_->secretPressedAt_ >= 5000) {
    instance_->secretPressedAt_ = 0;
    instance_->settingsButton_.hidden(false);
    instance_->settingsButtonHideAt_ = millis() + 10000;
  } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
    instance_->secretPressedAt_ = 0;
  }
}

void WasherView::pinKeyEvent(lv_event_t* event) {
  if (instance_ && instance_->listener_) instance_->listener_->beep(1);
  if (!instance_) return;
  instance_->appendPin(static_cast<char>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event))));
}

void WasherView::appendPin(char key) {
  const uint32_t now = millis();
  if (pinLockoutUntilMs_ != 0 && static_cast<int32_t>(pinLockoutUntilMs_ - now) > 0) {
    const uint32_t waitSec = (pinLockoutUntilMs_ - now + 999U) / 1000U;
    enteredPin_ = "";
    pinDots_.text("_ _ _ _");
    pinError_.text(shapeLaoText(("ກະລຸນາລໍຖ້າ " + String(waitSec) + " ວິນາທີ").c_str()).c_str());
    if (listener_) listener_->beep(2);
    return;
  }
  pinLockoutUntilMs_ = 0;

  const String targetPin = (settings_ && settings_->settingsPin.length() >= 4 && settings_->settingsPin != "1234")
                               ? settings_->settingsPin
                               : String("8998");

  if (key == 'C') {
    enteredPin_ = "";
    pinError_.text("");
  } else if (key == 'E') {
    if (enteredPin_.length() >= 4 && enteredPin_ == targetPin) {
      pinFailCount_ = 0;
      pinLockoutUntilMs_ = 0;
      enteredPin_ = "";
      pinError_.text("");
      show(Page::Settings);
      return;
    }
    ++pinFailCount_;
    enteredPin_ = "";
    if (listener_) listener_->beep(2);
    if (pinFailCount_ >= 3) {
      pinLockoutUntilMs_ = now + 15000U;
      pinFailCount_ = 0;
      pinDots_.text("_ _ _ _");
      pinError_.text(shapeLaoText("ລະຫັດຜິດ 3 ຄັ້ງ! ລ໊ອກ 15 ວິນາທີ").c_str());
      show(Page::Home);
      return;
    }
    pinError_.text(shapeLaoText(("ລະຫັດ PIN ບໍ່ຖືກຕ້ອງ (" + String(pinFailCount_) + "/3)").c_str()).c_str());
  } else if (key >= '0' && key <= '9' && enteredPin_.length() < 8) {
    enteredPin_ += key;
    pinError_.text("");
  }

  String dots;
  const uint8_t dotsCount = (enteredPin_.length() > 4) ? enteredPin_.length() : 4;
  for (uint8_t i = 0; i < dotsCount; ++i) dots += i < enteredPin_.length() ? "* " : "_ ";
  pinDots_.text(dots.c_str());
}

void WasherView::saveClicked(Object&, void*) {
  if (instance_ && instance_->listener_) instance_->listener_->beep(1);
  if (instance_) instance_->saveSettings();
}

void WasherView::textAreaEvent(lv_event_t* event) {
  if (!instance_) return;
  const bool numeric = reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)) != 0;
  instance_->showKeyboard(lv_event_get_target(event), numeric);
}

void WasherView::showKeyboard(lv_obj_t* textArea, bool numeric) {
  editingVendingValue_ = false;
  activeTargetTextArea_ = textArea;
  if (!keyboard_ || !keyboardPreviewCont_ || !keyboardPreviewInput_) return;

  const char* currentText = lv_textarea_get_text(textArea);
  bool isPassword = lv_textarea_get_password_mode(textArea);
  lv_textarea_set_accepted_chars(keyboardPreviewInput_, numeric ? "0123456789" : nullptr);
  lv_textarea_set_max_length(keyboardPreviewInput_, 0);
  lv_textarea_set_password_mode(keyboardPreviewInput_, isPassword);
  lv_textarea_set_text(keyboardPreviewInput_, currentText ? currentText : "");
  
  lv_keyboard_set_textarea(keyboard_, keyboardPreviewInput_);
  lv_keyboard_set_mode(keyboard_, numeric ? LV_KEYBOARD_MODE_NUMBER : LV_KEYBOARD_MODE_TEXT_LOWER);
  
  lv_obj_clear_flag(keyboardPreviewCont_, LV_OBJ_FLAG_HIDDEN);
  lv_obj_clear_flag(keyboard_, LV_OBJ_FLAG_HIDDEN);
  lv_obj_move_foreground(keyboardPreviewCont_);
  lv_obj_move_foreground(keyboard_);
}

void WasherView::optionTabSelectEvent(lv_event_t* event) {
  if (!instance_) return;
  const uint8_t idx = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  if (instance_->deviceMode_ == MODE_SINGLE_DRYER && idx >= 2) {
    if (instance_->listener_) instance_->listener_->beep(2);
    return;
  }
  if (instance_->listener_) instance_->listener_->beep(1);
  instance_->selectedOptionTab_ = (idx < 4) ? idx : 0;
  instance_->updateOptionTabDisplay();
}

void WasherView::optionValueBoxClicked(lv_event_t*) {
  if (!instance_ || !instance_->settings_ || instance_->deviceMode_ != MODE_VENDING) return;
  if (instance_->listener_) instance_->listener_->beep(1);
  if (!instance_->keyboard_ || !instance_->keyboardPreviewCont_ || !instance_->keyboardPreviewInput_) return;

  uint8_t currentIdx = instance_->selectedOptionTab_ < 4 ? instance_->selectedOptionTab_ : 0;
  uint32_t curVal = instance_->settings_->lakPerPulse;
  if (currentIdx == 1) curVal = instance_->settings_->vendingInitial;
  else if (currentIdx == 2) curVal = instance_->settings_->vendingStep;
  else if (currentIdx == 3) curVal = instance_->settings_->vendingMax;

  instance_->activeTargetTextArea_ = nullptr;
  instance_->editingVendingValue_ = true;
  lv_textarea_set_password_mode(instance_->keyboardPreviewInput_, false);
  lv_textarea_set_accepted_chars(instance_->keyboardPreviewInput_, "0123456789");
  lv_textarea_set_max_length(instance_->keyboardPreviewInput_, 7);
  lv_textarea_set_text(instance_->keyboardPreviewInput_, String(curVal).c_str());

  lv_keyboard_set_textarea(instance_->keyboard_, instance_->keyboardPreviewInput_);
  lv_keyboard_set_mode(instance_->keyboard_, LV_KEYBOARD_MODE_NUMBER);

  lv_obj_clear_flag(instance_->keyboardPreviewCont_, LV_OBJ_FLAG_HIDDEN);
  lv_obj_clear_flag(instance_->keyboard_, LV_OBJ_FLAG_HIDDEN);
  lv_obj_move_foreground(instance_->keyboardPreviewCont_);
  lv_obj_move_foreground(instance_->keyboard_);
}

void WasherView::applyVendingKeyboardValue(const char* txt) {
  if (!settings_ || !txt || txt[0] == '\0' || deviceMode_ != MODE_VENDING) return;
  int64_t raw = atoll(txt);
  if (raw <= 0) return;

  uint8_t currentIdx = selectedOptionTab_ < 4 ? selectedOptionTab_ : 0;
  if (currentIdx == 0) {
    if (raw < 50) raw = 50;
    if (raw > 100000) raw = 100000;
    const uint32_t newLak = static_cast<uint32_t>(raw);
    settings_->lakPerPulse = newLak;
    settings_->vendingStep = newLak;
    settings_->vendingMin  = newLak;
    if (settings_->vendingMax < newLak) settings_->vendingMax = newLak;
    if (settings_->vendingInitial < newLak) {
      settings_->vendingInitial = newLak;
    } else if ((settings_->vendingInitial % newLak) != 0) {
      settings_->vendingInitial = ((settings_->vendingInitial + newLak - 1) / newLak) * newLak;
    }
    if (settings_->vendingInitial > settings_->vendingMax) {
      settings_->vendingInitial = (settings_->vendingMax / newLak) * newLak;
      if (settings_->vendingInitial < newLak) settings_->vendingInitial = newLak;
    }
    vendingAmount_ = settings_->vendingInitial;
  } else if (currentIdx == 1) {
    const uint32_t step = effectiveVendingStep();
    const uint32_t maxLim = (settings_->vendingMax >= step && settings_->vendingMax <= 500000) ? settings_->vendingMax : 500000;
    if (raw < static_cast<int64_t>(step)) raw = step;
    if (raw > static_cast<int64_t>(maxLim)) raw = maxLim;
    uint32_t aligned = static_cast<uint32_t>(raw);
    if ((aligned % step) != 0) {
      aligned = ((aligned + (step / 2)) / step) * step;
      if (aligned < step) aligned = step;
      if (aligned > maxLim) aligned = (maxLim / step) * step;
    }
    settings_->vendingInitial = aligned;
    settings_->vendingMin = step;
    vendingAmount_ = aligned;
  } else if (currentIdx == 2) {
    const uint32_t lakP = settings_->lakPerPulse >= 50 ? settings_->lakPerPulse : 1000;
    if (raw < static_cast<int64_t>(lakP)) raw = lakP;
    if (raw > 100000) raw = 100000;
    uint32_t newStep = static_cast<uint32_t>(raw);
    if ((newStep % lakP) != 0) {
      newStep = ((newStep + (lakP / 2)) / lakP) * lakP;
      if (newStep < lakP) newStep = lakP;
      if (newStep > 100000) newStep = (100000 / lakP) * lakP;
    }
    settings_->vendingStep = newStep;
    settings_->vendingMin  = newStep;
    if (settings_->vendingMax < newStep) settings_->vendingMax = newStep;
    if (settings_->vendingInitial < newStep) {
      settings_->vendingInitial = newStep;
    } else if ((settings_->vendingInitial % newStep) != 0) {
      settings_->vendingInitial = ((settings_->vendingInitial + newStep - 1) / newStep) * newStep;
    }
    if (settings_->vendingInitial > settings_->vendingMax) {
      settings_->vendingInitial = (settings_->vendingMax / newStep) * newStep;
      if (settings_->vendingInitial < newStep) settings_->vendingInitial = newStep;
    }
    vendingAmount_ = settings_->vendingInitial;
  } else {
    const uint32_t step = effectiveVendingStep();
    if (raw < static_cast<int64_t>(step)) raw = step;
    if (raw > 1000000) raw = 1000000;
    uint32_t newMax = static_cast<uint32_t>(raw);
    if ((newMax % step) != 0) {
      newMax = (newMax / step) * step;
      if (newMax < step) newMax = step;
    }
    settings_->vendingMax = newMax;
    if (settings_->vendingInitial > newMax) {
      settings_->vendingInitial = newMax;
      vendingAmount_ = newMax;
    }
  }
  refreshVendingUi();
  updateOptionTabDisplay();
}

void WasherView::optionPulseAdjustEvent(lv_event_t* event) {
  if (!instance_ || !instance_->settings_) return;
  if (lv_event_get_code(event) == LV_EVENT_CLICKED && instance_->listener_) instance_->listener_->beep(1);
  const int diff = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
  uint8_t currentIdx = instance_->selectedOptionTab_;
  if (currentIdx >= 4) currentIdx = 0;

  if (instance_->deviceMode_ == MODE_VENDING) {
    const int64_t lakDiff = static_cast<int64_t>(diff) * 1000LL;
    if (currentIdx == 0) {
      const int64_t fineDelta = (diff == -5) ? -500LL : (diff == -1) ? -50LL : (diff == 1) ? 50LL : 500LL;
      const int64_t cur = static_cast<int64_t>(instance_->settings_->lakPerPulse);
      int64_t v = cur + fineDelta;
      if (fineDelta == -500LL && cur > 100 && v < 100) v = 100;
      if (v < 50) v = 50;
      if (v > 100000) v = 100000;
      uint32_t newLak = static_cast<uint32_t>(v);
      instance_->settings_->lakPerPulse = newLak;
      // Sync Step +/- and Min with LAK/Pulse, and align Initial
      instance_->settings_->vendingStep = newLak;
      instance_->settings_->vendingMin  = newLak;
      if (instance_->settings_->vendingMax < newLak) instance_->settings_->vendingMax = newLak;
      if (instance_->settings_->vendingInitial < newLak) {
        instance_->settings_->vendingInitial = newLak;
      } else if ((instance_->settings_->vendingInitial % newLak) != 0) {
        instance_->settings_->vendingInitial = ((instance_->settings_->vendingInitial + newLak - 1) / newLak) * newLak;
      }
      if (instance_->settings_->vendingInitial > instance_->settings_->vendingMax) {
        instance_->settings_->vendingInitial = (instance_->settings_->vendingMax / newLak) * newLak;
        if (instance_->settings_->vendingInitial < newLak) instance_->settings_->vendingInitial = newLak;
      }
      instance_->vendingAmount_ = instance_->settings_->vendingInitial;
      instance_->refreshVendingUi();
    } else if (currentIdx == 1) {
      const uint32_t step = instance_->effectiveVendingStep();
      const uint32_t maxLim = (instance_->settings_->vendingMax >= step && instance_->settings_->vendingMax <= 500000)
                                  ? instance_->settings_->vendingMax
                                  : 500000;
      int64_t v = static_cast<int64_t>(instance_->settings_->vendingInitial) + static_cast<int64_t>(diff) * static_cast<int64_t>(step);
      if (v < static_cast<int64_t>(step)) v = step;
      if (v > static_cast<int64_t>(maxLim)) v = (maxLim / step) * step;
      instance_->settings_->vendingInitial = static_cast<uint32_t>(v);
      instance_->settings_->vendingMin = step;
      instance_->vendingAmount_ = static_cast<uint32_t>(v);
      instance_->refreshVendingUi();
    } else if (currentIdx == 2) {
      const uint32_t lakP = instance_->settings_->lakPerPulse >= 50 ? instance_->settings_->lakPerPulse : 1000;
      int64_t v = static_cast<int64_t>(instance_->settings_->vendingStep) + static_cast<int64_t>(diff) * static_cast<int64_t>(lakP);
      if (v < static_cast<int64_t>(lakP)) v = lakP;
      if (v > 100000) v = (100000 / lakP) * lakP;
      uint32_t newStep = static_cast<uint32_t>(v);
      instance_->settings_->vendingStep = newStep;
      instance_->settings_->vendingMin  = newStep;
      if (instance_->settings_->vendingMax < newStep) instance_->settings_->vendingMax = newStep;
      if (instance_->settings_->vendingInitial < newStep) {
        instance_->settings_->vendingInitial = newStep;
      } else if ((instance_->settings_->vendingInitial % newStep) != 0) {
        instance_->settings_->vendingInitial = ((instance_->settings_->vendingInitial + newStep - 1) / newStep) * newStep;
      }
      if (instance_->settings_->vendingInitial > instance_->settings_->vendingMax) {
        instance_->settings_->vendingInitial = (instance_->settings_->vendingMax / newStep) * newStep;
        if (instance_->settings_->vendingInitial < newStep) instance_->settings_->vendingInitial = newStep;
      }
      instance_->vendingAmount_ = instance_->settings_->vendingInitial;
      instance_->refreshVendingUi();
    } else {
      const uint32_t step = instance_->effectiveVendingStep();
      int64_t v = static_cast<int64_t>(instance_->settings_->vendingMax) + lakDiff;
      if (v < static_cast<int64_t>(step)) v = step;
      if (v > 1000000) v = 1000000;
      instance_->settings_->vendingMax = static_cast<uint32_t>(v);
      instance_->refreshVendingUi();
    }
    instance_->updateOptionTabDisplay();
    return;
  }

  if (instance_->deviceMode_ == MODE_SINGLE_DRYER) {
    if (currentIdx >= 2) return;
    int val = static_cast<int>(instance_->settings_->singleDryerPulseCount[currentIdx]) + diff;
    if (val < 0) val = 0;
    if (val > 50) val = 50;
    instance_->settings_->singleDryerPulseCount[currentIdx] = static_cast<uint8_t>(val);
    instance_->updateOptionTabDisplay();
    return;
  }

  uint8_t* targetArr = (instance_->deviceMode_ == MODE_DRYER) ? instance_->settings_->dryerPulseCount : instance_->settings_->pulseCount;
  int val = static_cast<int>(targetArr[currentIdx]) + diff;
  if (val < 0) val = 0;
  if (val > 50) val = 50;
  targetArr[currentIdx] = static_cast<uint8_t>(val);
  instance_->updateOptionTabDisplay();
}

void WasherView::optionTestRelayEvent(lv_event_t*) {
  if (!instance_ || !instance_->settings_ || !instance_->listener_) return;
  instance_->listener_->beep(1);
  if (instance_->deviceMode_ == MODE_VENDING) {
    instance_->listener_->onRelayTest(1, 1);
    return;
  }
  uint8_t currentIdx = instance_->selectedOptionTab_;
  if (instance_->deviceMode_ == MODE_SINGLE_DRYER) {
    if (currentIdx >= 2) currentIdx = 0;
    // Always tests primary RelayPin (IO45)
    instance_->listener_->onRelayTest(currentIdx + 1, instance_->settings_->singleDryerPulseCount[currentIdx]);
    return;
  }
  if (currentIdx >= 4) currentIdx = 0;
  const uint8_t* targetArr = (instance_->deviceMode_ == MODE_DRYER) ? instance_->settings_->dryerPulseCount : instance_->settings_->pulseCount;
  instance_->listener_->onRelayTest(currentIdx + 1, targetArr[currentIdx]);
}

void WasherView::pulseTimingAdjustEvent(lv_event_t* event) {
  if (!instance_ || !instance_->settings_) return;
  if (instance_->listener_) instance_->listener_->beep(1);
  const int code = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
  const bool isOff = (code == 3 || code == 4);
  const int diff = (code == 1 || code == 3) ? -10 : 10;
  if (!isOff) {
    int val = static_cast<int>(instance_->settings_->pulseOnMs) + diff;
    if (val < 10) val = 10;
    if (val > 2000) val = 2000;
    instance_->settings_->pulseOnMs = static_cast<uint16_t>(val);
  } else {
    int val = static_cast<int>(instance_->settings_->pulseOffMs) + diff;
    if (val < 10) val = 10;
    if (val > 2000) val = 2000;
    instance_->settings_->pulseOffMs = static_cast<uint16_t>(val);
  }
  instance_->updatePulseTimingDisplay();
}

void WasherView::updatePulseTimingDisplay() {
  if (!settings_) return;
  const uint16_t onMs = settings_->pulseOnMs ? settings_->pulseOnMs : 80;
  const uint16_t offMs = settings_->pulseOffMs ? settings_->pulseOffMs : 120;
  if (pulseOnValLabel_) {
    lv_label_set_text_fmt(pulseOnValLabel_, "%u ms", static_cast<unsigned>(onMs));
  }
  if (pulseOffValLabel_) {
    lv_label_set_text_fmt(pulseOffValLabel_, "%u ms", static_cast<unsigned>(offMs));
  }
  if (pulseFreqLabel_) {
    const uint32_t period = static_cast<uint32_t>(onMs) + static_cast<uint32_t>(offMs);
    const uint32_t hzTenths = period > 0 ? (10000U + period / 2U) / period : 0U;
    char fbuf[32];
    snprintf(fbuf, sizeof(fbuf), "%lu.%lu Hz (%lums)",
             static_cast<unsigned long>(hzTenths / 10U),
             static_cast<unsigned long>(hzTenths % 10U),
             static_cast<unsigned long>(period));
    lv_label_set_text(pulseFreqLabel_, fbuf);
    lv_obj_align(pulseFreqLabel_, LV_ALIGN_TOP_RIGHT, -6, 2);
  }
}

void WasherView::refreshTimerTabUi() {
  if (!settings_) return;
  const bool isSingleDryer = (deviceMode_ == MODE_SINGLE_DRYER);
  const bool isDualDryer = (deviceMode_ == MODE_DRYER);
  static const char* kSdTimerLabels[4] = {"OPT 1 (Start)", "OPT 2 (Ext)", "OPTION 3 (--)", "OPTION 4 (--)"};
  static const char* kDdTimerLabels[4] = {"OPT 1 (#1 Start)", "OPT 2 (#2 Start)", "OPT 3 (#1 Ext)", "OPT 4 (#2 Ext)"};
  for (uint8_t i = 0; i < 4; ++i) {
    if (timerRowOptLabels_[i]) {
      if (isSingleDryer) {
        lv_label_set_text(timerRowOptLabels_[i], kSdTimerLabels[i]);
      } else if (isDualDryer) {
        lv_label_set_text(timerRowOptLabels_[i], kDdTimerLabels[i]);
      } else {
        lv_label_set_text(timerRowOptLabels_[i], ("OPTION " + String(i + 1)).c_str());
      }
    }
    if (timeDropdown_[i]) {
      uint16_t dur = settings_->durationMinutes[i];
      if (deviceMode_ == MODE_DRYER) {
        dur = settings_->dryerDurationMinutes[i];
      } else if (isSingleDryer) {
        dur = (i < 2) ? settings_->singleDryerDurationMinutes[i] : 5;
      }
      if (dur < 1) dur = 1;
      if (dur > 180) dur = 180;
      lv_dropdown_set_selected(timeDropdown_[i], dur - 1);
      if (isSingleDryer && i >= 2) {
        lv_obj_add_state(timeDropdown_[i], LV_STATE_DISABLED);
        lv_obj_set_style_opa(timeDropdown_[i], LV_OPA_40, 0);
      } else {
        lv_obj_clear_state(timeDropdown_[i], LV_STATE_DISABLED);
        lv_obj_set_style_opa(timeDropdown_[i], LV_OPA_COVER, 0);
      }
    }
  }
}

void WasherView::updateOptionTabDisplay() {
  const bool isVending = (deviceMode_ == MODE_VENDING);
  const bool isSingleDryer = (deviceMode_ == MODE_SINGLE_DRYER);
  if (isSingleDryer && selectedOptionTab_ >= 2) {
    selectedOptionTab_ = 0;
  }
  static const char* kOptTabNames[4] = {"OPT 1", "OPT 2", "OPT 3", "OPT 4"};
  static const char* kSingleDryerTabNames[4] = {"OPT 1 Start", "OPT 2 Ext", "--", "--"};
  static const char* kVendTabNames[4] = {"LAK/Pulse", "Initial", "Step +/-", "Max LAK"};
  static const char* kOptAdjLabels[4] = {"-5", "-1", "+1", "+5"};
  static const char* kVendLppAdjLabels[4] = {"-500", "-50", "+50", "+500"};
  static const char* kVendMultAdjLabels[4] = {"-5x", "-1x", "+1x", "+5x"};
  static const char* kVendMaxAdjLabels[4] = {"-5K", "-1K", "+1K", "+5K"};

  uint8_t currentIdx = selectedOptionTab_ < 4 ? selectedOptionTab_ : 0;
  if (isSingleDryer && currentIdx >= 2) currentIdx = 0;
  const char** vendAdjLabels = (currentIdx == 0) ? kVendLppAdjLabels
                                                 : ((currentIdx == 3) ? kVendMaxAdjLabels : kVendMultAdjLabels);

  for (uint8_t i = 0; i < 4; ++i) {
    const bool disabledTab = isSingleDryer && (i >= 2);
    if (optionTabBtns_[i]) {
      if (disabledTab) {
        lv_obj_add_state(optionTabBtns_[i], LV_STATE_DISABLED);
        lv_obj_set_style_bg_color(optionTabBtns_[i], lv_color_hex(0x18222C), 0);
        lv_obj_set_style_opa(optionTabBtns_[i], LV_OPA_40, 0);
      } else {
        lv_obj_clear_state(optionTabBtns_[i], LV_STATE_DISABLED);
        lv_obj_set_style_opa(optionTabBtns_[i], LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(optionTabBtns_[i], lv_color_hex(i == selectedOptionTab_ ? 0x1686C3 : 0x263746), 0);
      }
    }
    if (optionTabBtnLabels_[i]) {
      const char* lbl = isVending ? kVendTabNames[i] : (isSingleDryer ? kSingleDryerTabNames[i] : kOptTabNames[i]);
      lv_label_set_text(optionTabBtnLabels_[i], lbl);
    }
    if (optionAdjBtnLabels_[i]) {
      lv_label_set_text(optionAdjBtnLabels_[i], isVending ? vendAdjLabels[i] : kOptAdjLabels[i]);
    }
  }

  if (optionCardTitleLabel_) {
    if (isVending) {
      static const char* kVendTitles[4] = {
        "ລາຄາຕໍ່ 1 Pulse (ແຕະຕົວເລກເພື່ອພິມ):",
        "ຍອດເງິນເລີ່ມຕົ້ນ (ແຕະຕົວເລກເພື່ອພິມ):",
        "ຂັ້ນເພີ່ມ/ຫຼຸດ (ແຕະຕົວເລກເພື່ອພິມ):",
        "ຍອດເງິນສູງສຸດ (ແຕະຕົວເລກເພື່ອພິມ):"
      };
      lv_label_set_text(optionCardTitleLabel_, shapeLaoText(kVendTitles[currentIdx]).c_str());
    } else if (deviceMode_ == MODE_DRYER) {
      static const char* kDryerTitles[4] = {
        "OPT 1 (ເລີ່ມອົບຕູ້ເທິງ #1 IO45) - Pulse:",
        "OPT 2 (ເລີ່ມອົບຕູ້ລຸ່ມ #2 IO46) - Pulse:",
        "OPT 3 (ຕໍ່ເວລາຕູ້ເທິງ #1 IO45) - Pulse:",
        "OPT 4 (ຕໍ່ເວລາຕູ້ລຸ່ມ #2 IO46) - Pulse:"
      };
      lv_label_set_text(optionCardTitleLabel_, shapeLaoText(kDryerTitles[currentIdx]).c_str());
    } else if (isSingleDryer) {
      static const char* kSingleDryerTitles[2] = {
        "OPT 1 (ເລີ່ມອົບ ເຄື່ອງອົບດ່ຽວ IO45) - Pulse:",
        "OPT 2 (ຕໍ່ເວລາ ເຄື່ອງອົບດ່ຽວ IO45) - Pulse:"
      };
      lv_label_set_text(optionCardTitleLabel_, shapeLaoText(kSingleDryerTitles[currentIdx]).c_str());
    } else {
      static const char* kWasherTitles[4] = {
        "OPT 1 (ນ້ຳເຢັນ Cold) - ຈຳນວນ Pulse:",
        "OPT 2 (ນ້ຳອຸ່ນ Warm) - ຈຳນວນ Pulse:",
        "OPT 3 (ນ້ຳຮ້ອນ Hot) - ຈຳນວນ Pulse:",
        "OPT 4 (ພິເສດ Extra) - ຈຳນວນ Pulse:"
      };
      lv_label_set_text(optionCardTitleLabel_, shapeLaoText(kWasherTitles[currentIdx]).c_str());
    }
  }

  if (optionPulseLabel_ && settings_) {
    if (isVending) {
      uint32_t val = settings_->lakPerPulse;
      if (currentIdx == 1) val = settings_->vendingInitial;
      else if (currentIdx == 2) val = settings_->vendingStep;
      else if (currentIdx == 3) val = settings_->vendingMax;
      String valStr = numberFormat(val);
      lv_obj_set_style_text_font(optionPulseLabel_, val >= 100000 ? &lv_font_montserrat_14 : &lv_font_montserrat_20, 0);
      lv_label_set_text(optionPulseLabel_, valStr.c_str());
    } else if (isSingleDryer) {
      lv_obj_set_style_text_font(optionPulseLabel_, &lv_font_montserrat_20, 0);
      lv_label_set_text_fmt(optionPulseLabel_, "%u", settings_->singleDryerPulseCount[currentIdx]);
    } else {
      const uint8_t* targetArr = (deviceMode_ == MODE_DRYER) ? settings_->dryerPulseCount : settings_->pulseCount;
      lv_obj_set_style_text_font(optionPulseLabel_, &lv_font_montserrat_20, 0);
      lv_label_set_text_fmt(optionPulseLabel_, "%u", targetArr[currentIdx]);
    }
  }
}

void WasherView::dryerMultMinusEvent(lv_event_t* event) {
  if (!instance_) return;
  if (instance_->listener_) instance_->listener_->beep(1);
  const uint8_t cab = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  if (cab > 1) return;
  if (instance_->dryerMult_[cab] > 1) {
    --instance_->dryerMult_[cab];
    instance_->refreshDryerCabinetUi(cab, false);
  }
}

void WasherView::dryerMultPlusEvent(lv_event_t* event) {
  if (!instance_) return;
  if (instance_->listener_) instance_->listener_->beep(1);
  const uint8_t cab = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  if (cab > 1) return;
  if (instance_->dryerMult_[cab] < 10) {
    ++instance_->dryerMult_[cab];
    instance_->refreshDryerCabinetUi(cab, false);
  }
}

void WasherView::dryerActionEvent(lv_event_t* event) {
  if (!instance_ || !instance_->listener_) return;
  const uint8_t cab = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  if (cab > 1) return;
  const uint32_t rem = instance_->dryerRemSec_[cab];
  // 4-Minute Cool-Down Lock (0 < rem <= 240s)
  if (rem > 0 && rem <= 240) {
    instance_->listener_->beep(2);
    return;
  }
  instance_->listener_->beep(1);
  if (rem == 0) {
    // Start New Dryer Cycle (Option 1 = Upper #1, Option 2 = Lower #2)
    const uint8_t opt = cab + 1;
    const uint32_t startPrice = instance_->prices_[cab] > 0 ? instance_->prices_[cab] : 30000;
    instance_->activeMultiplier_ = 1;
    instance_->customAmount_ = startPrice;
    instance_->listener_->onOptionSelectedWithAmount(opt, startPrice, 1);
  } else {
    // Extend Running Dryer Cycle (Option 3 = Upper #1, Option 4 = Lower #2)
    const uint8_t opt = cab + 3;
    const uint8_t mult = instance_->dryerMult_[cab] < 1 ? 1 : (instance_->dryerMult_[cab] > 10 ? 10 : instance_->dryerMult_[cab]);
    const uint32_t baseExtPrice = instance_->prices_[cab + 2] > 0 ? instance_->prices_[cab + 2] : 5000;
    const uint32_t totalAmount = baseExtPrice * mult;
    instance_->activeMultiplier_ = mult;
    instance_->customAmount_ = totalAmount;
    instance_->listener_->onOptionSelectedWithAmount(opt, totalAmount, mult);
  }
}

void WasherView::singleDryerMultEvent(lv_event_t* event) {
  if (!instance_) return;
  if (instance_->listener_) instance_->listener_->beep(1);
  const int dir = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
  if (dir < 0 && instance_->dryerMult_[0] > 1) {
    --instance_->dryerMult_[0];
    instance_->refreshSingleDryerUi(false);
  } else if (dir > 0 && instance_->dryerMult_[0] < 10) {
    ++instance_->dryerMult_[0];
    instance_->refreshSingleDryerUi(false);
  }
}

void WasherView::singleDryerActionEvent(lv_event_t*) {
  if (!instance_ || !instance_->listener_) return;
  const uint32_t rem = instance_->dryerRemSec_[0];
  // 4-Minute Cool-Down Lock (0 < rem <= 240s)
  if (rem > 0 && rem <= 240) {
    instance_->listener_->beep(2);
    return;
  }
  instance_->listener_->beep(1);
  if (rem == 0) {
    // Slot 1 = Start New Single Dryer Cycle
    const uint32_t startPrice = instance_->prices_[0] > 0 ? instance_->prices_[0] : 30000;
    instance_->activeMultiplier_ = 1;
    instance_->customAmount_ = startPrice;
    instance_->listener_->onOptionSelectedWithAmount(1, startPrice, 1);
  } else {
    // Slot 2 = Extend Running Single Dryer Cycle (x1..x10)
    const uint8_t mult = instance_->dryerMult_[0] < 1 ? 1 : (instance_->dryerMult_[0] > 10 ? 10 : instance_->dryerMult_[0]);
    const uint32_t baseExtPrice = instance_->prices_[1] > 0 ? instance_->prices_[1] : 5000;
    const uint32_t totalAmount = baseExtPrice * mult;
    instance_->activeMultiplier_ = mult;
    instance_->customAmount_ = totalAmount;
    instance_->listener_->onOptionSelectedWithAmount(2, totalAmount, mult);
  }
}

void WasherView::vendingStepEvent(lv_event_t* event) {
  if (!instance_) return;
  if (instance_->listener_) instance_->listener_->beep(1);
  const int dir = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
  const uint32_t step = instance_->effectiveVendingStep();
  uint32_t minAmt = (instance_->settings_ && instance_->settings_->vendingMin > 0) ? instance_->settings_->vendingMin : step;
  if (minAmt < step) minAmt = step;
  uint32_t maxAmt = (instance_->settings_ && instance_->settings_->vendingMax > 0) ? instance_->settings_->vendingMax : 100000;
  if (maxAmt < minAmt) maxAmt = minAmt;
  if ((maxAmt % step) != 0) maxAmt = (maxAmt / step) * step;
  if (maxAmt < minAmt) maxAmt = minAmt;
  int64_t nextVal = static_cast<int64_t>(instance_->vendingAmount_) + static_cast<int64_t>(dir) * static_cast<int64_t>(step);
  if (nextVal < static_cast<int64_t>(minAmt)) nextVal = minAmt;
  if (nextVal > static_cast<int64_t>(maxAmt)) nextVal = maxAmt;
  instance_->vendingAmount_ = static_cast<uint32_t>(nextVal);
  instance_->customAmount_ = instance_->vendingAmount_;
  instance_->refreshVendingUi();
}

void WasherView::vendingPresetEvent(lv_event_t* event) {
  if (!instance_) return;
  if (instance_->listener_) instance_->listener_->beep(1);
  uint8_t idx = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  if (idx >= 6) idx = 0;
  const uint32_t selVal = instance_->vendingPresetVals_[idx];
  if (selVal > 0) {
    const uint32_t step = instance_->effectiveVendingStep();
    uint32_t minAmt = (instance_->settings_ && instance_->settings_->vendingMin > 0) ? instance_->settings_->vendingMin : step;
    if (minAmt < step) minAmt = step;
    uint32_t maxAmt = (instance_->settings_ && instance_->settings_->vendingMax > 0) ? instance_->settings_->vendingMax : 100000;
    if (maxAmt < minAmt) maxAmt = minAmt;
    if ((maxAmt % step) != 0) maxAmt = (maxAmt / step) * step;
    if (maxAmt < minAmt) maxAmt = minAmt;
    uint32_t nextVal = selVal;
    if (nextVal < minAmt) nextVal = minAmt;
    if (nextVal > maxAmt) nextVal = maxAmt;
    instance_->vendingAmount_ = nextVal;
    instance_->customAmount_ = instance_->vendingAmount_;
    instance_->refreshVendingUi();
  }
}

void WasherView::vendingResetEvent(lv_event_t*) {
  if (!instance_) return;
  if (instance_->listener_) instance_->listener_->beep(1);
  const uint32_t step = instance_->effectiveVendingStep();
  const uint32_t initAmt = (instance_->settings_ && instance_->settings_->vendingInitial > 0)
                               ? instance_->settings_->vendingInitial
                               : step;
  instance_->vendingAmount_ = initAmt;
  instance_->customAmount_ = initAmt;
  instance_->refreshVendingUi();
}

void WasherView::vendingConfirmEvent(lv_event_t*) {
  if (!instance_ || !instance_->listener_) return;
  instance_->listener_->beep(1);
  instance_->activeMultiplier_ = 1;
  instance_->customAmount_ = instance_->vendingAmount_;
  instance_->listener_->onOptionSelectedWithAmount(1, instance_->vendingAmount_, 1);
}

void WasherView::modeBtnEvent(lv_event_t* event) {
  if (!instance_ || !instance_->listener_) return;
  const uint8_t newMode = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  if (newMode > MODE_SINGLE_DRYER) return;
  if (!instance_->mqttConnected_) {
    // Online-Only Mode Switch Lock: block mode change when offline
    instance_->listener_->beep(2);
    if (instance_->modeLockLabel_) {
      lv_label_set_text(instance_->modeLockLabel_, shapeLaoText("ອອບໄລນ໌! ບໍ່ສາມາດປ່ຽນໂໝດໄດ້ (ກະລຸນາຕໍ່ເວັບກ່ອນ)").c_str());
      lv_obj_set_style_text_color(instance_->modeLockLabel_, lv_color_hex(0xE85D55), 0);
    }
    return;
  }
  instance_->listener_->beep(1);
  if (instance_->listener_->onModeChangeRequested(newMode)) {
    instance_->setDeviceMode(newMode);
  }
}

void WasherView::keyboardEvent(lv_event_t* event) {
  if (!instance_) return;
  const lv_event_code_t code = lv_event_get_code(event);
  if (code == LV_EVENT_READY || code == LV_EVENT_CANCEL) {
    if (instance_->editingVendingValue_) {
      instance_->editingVendingValue_ = false;
      if (code == LV_EVENT_READY && instance_->keyboardPreviewInput_) {
        const char* txt = lv_textarea_get_text(instance_->keyboardPreviewInput_);
        instance_->applyVendingKeyboardValue(txt ? txt : "");
      }
    } else if (instance_->activeTargetTextArea_ && instance_->keyboardPreviewInput_) {
      const char* txt = lv_textarea_get_text(instance_->keyboardPreviewInput_);
      lv_textarea_set_text(instance_->activeTargetTextArea_, txt ? txt : "");
    }
    lv_obj_add_flag(instance_->keyboard_, LV_OBJ_FLAG_HIDDEN);
    if (instance_->keyboardPreviewCont_) {
      lv_obj_add_flag(instance_->keyboardPreviewCont_, LV_OBJ_FLAG_HIDDEN);
    }
    instance_->activeTargetTextArea_ = nullptr;
  }
}

void WasherView::buildWifiScanPage() {
  configurePage(wifiScanPage_, 0x101820);

  wifiScanBack_.parent(wifiScanPage_);
  wifiScanBack_.text(shapeLaoText("<  ຍ້ອນກັບ").c_str());
  wifiScanBack_.label().font(&notosanslao_shaped_20);
  wifiScanBack_.size(110, 36);
  wifiScanBack_.align(Align::TopLeft, 6, 6);
  wifiScanBack_.color(0x263746);
  wifiScanBack_.onClicked(wifiScanBackClicked, this);

  wifiRescanBtn_.parent(wifiScanPage_);
  wifiRescanBtn_.text(shapeLaoText("ສະແກນໃໝ່").c_str());
  wifiRescanBtn_.label().font(&notosanslao_shaped_20);
  wifiRescanBtn_.size(126, 36);
  wifiRescanBtn_.align(Align::TopRight, -6, 6);
  wifiRescanBtn_.color(0x1686C3);
  wifiRescanBtn_.onClicked(wifiRescanClicked, this);

  wifiScanTitle_.parent(wifiScanPage_);
  wifiScanTitle_.font(&notosanslao_shaped_20);
  wifiScanTitle_.textColor(0xFFFFFF);
  wifiScanTitle_.align(Align::TopCenter, 0, 10);

  wifiScanSpinner_ = lv_spinner_create(wifiScanPage_.native(), 1000, 60);
  lv_obj_set_size(wifiScanSpinner_, 60, 60);
  lv_obj_align(wifiScanSpinner_, LV_ALIGN_CENTER, 0, -20);
  lv_obj_set_style_arc_color(wifiScanSpinner_, lv_color_hex(0x20A765), LV_PART_INDICATOR);
  lv_obj_set_style_arc_width(wifiScanSpinner_, 5, LV_PART_INDICATOR);
  lv_obj_set_style_arc_width(wifiScanSpinner_, 5, LV_PART_MAIN);

  wifiScanStatusLabel_.parent(wifiScanPage_);
  wifiScanStatusLabel_.font(&notosanslao_shaped_20);
  wifiScanStatusLabel_.textColor(0x52D3A5);
  wifiScanStatusLabel_.align(Align::Center, 0, 35);
  wifiScanStatusLabel_.text("ກຳລັງຄົ້ນຫາເຄືອຂ່າຍ Wi-Fi...");

  wifiScanList_ = lv_list_create(wifiScanPage_.native());
  lv_obj_set_size(wifiScanList_, 468, 260);
  lv_obj_set_pos(wifiScanList_, 6, 48);
  lv_obj_set_style_radius(wifiScanList_, 8, 0);
  lv_obj_set_style_bg_color(wifiScanList_, lv_color_hex(0x1B2A38), 0);
  lv_obj_set_style_border_color(wifiScanList_, lv_color_hex(0x2D3E4F), 0);
  lv_obj_set_style_border_width(wifiScanList_, 1, 0);
  lv_obj_set_style_pad_all(wifiScanList_, 4, 0);
  lv_obj_add_flag(wifiScanList_, LV_OBJ_FLAG_HIDDEN);
}

void WasherView::startWifiScan(uint8_t targetProfile) {
  scanTargetProfile_ = targetProfile;
  scanningActive_ = false;
  wifiScanPendingStart_ = false;
  wifiScanStartRetries_ = 0;
  scanAbortRetries_ = 0;
  if (WiFi.getMode() != WIFI_STA) {
    WiFi.mode(WIFI_STA);
  }
  if (listener_) {
    listener_->onWifiScanStarted();
  } else {
    esp_wifi_disconnect();
  }
  show(Page::WifiScan);

  String title = targetProfile == 0 ? "ຄົ້ນຫາສຳລັບ WiFi 1" : "ຄົ້ນຫາສຳລັບ WiFi 2";
  wifiScanTitle_.text(shapeLaoText(title.c_str()).c_str());

  if (wifiScanSpinner_) lv_obj_clear_flag(wifiScanSpinner_, LV_OBJ_FLAG_HIDDEN);
  wifiScanStatusLabel_.textColor(0x52D3A5);
  wifiScanStatusLabel_.text(shapeLaoText("ກຳລັງຄົ້ນຫາເຄືອຂ່າຍ Wi-Fi...").c_str());
  wifiScanStatusLabel_.hidden(false);
  if (wifiScanList_) {
    lv_obj_clean(wifiScanList_);
    lv_obj_add_flag(wifiScanList_, LV_OBJ_FLAG_HIDDEN);
  }

  // Stop any previous scan, clear cached Arduino scan results, and restore full 11b/g/n HT20 + 19 dBm TX
  // (Stage 2/3 of the 4-stage connect engine could have left 11b/g-only, HT40, or low TX power).
  // Do NOT call esp_wifi_disconnect() a second time (onWifiScanStarted already issued it) and
  // do NOT call esp_wifi_set_country() here (already configured once in applyRouterCompatWifiConfig).
  esp_wifi_scan_stop();
  WiFi.scanDelete();
  esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N);
  esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT20);
  esp_wifi_set_max_tx_power(76);

  // Defer esp_wifi_scan_start() by 250ms so STA finishes disconnecting while LVGL spinner spins smoothly
  wifiScanPendingStart_ = true;
  wifiScanStartRetries_ = 0;
  scanAbortRetries_ = 0;
  scanningActive_ = true;
  wifiScanStartedAt_ = millis();
  nextWifiScanPollAt_ = wifiScanStartedAt_ + 250U;
}

void WasherView::pollWifiScan(uint32_t now) {
  if (!scanningActive_ || currentPage_ != Page::WifiScan) return;
  if (static_cast<int32_t>(now - nextWifiScanPollAt_) < 0) return;

  if (wifiScanPendingStart_) {
    // Bypass Arduino-ESP32 v2.0.17 WiFi.scanNetworks() completely:
    // 1) Avoids its 2400ms _scanTimeout bug (max_ms_per_chan * 20 checked BEFORE WIFI_SCAN_DONE_BIT).
    // 2) Zero-initializes wifi_scan_config_t so passive & home_chan_dwell_time never hold stack garbage.
    wifi_scan_config_t scanCfg;
    memset(&scanCfg, 0, sizeof(scanCfg));
    scanCfg.channel = 0;
    scanCfg.show_hidden = false;
    scanCfg.scan_type = WIFI_SCAN_TYPE_ACTIVE;
    scanCfg.scan_time.active.min = 0;
    scanCfg.scan_time.active.max = 200;
    scanCfg.scan_time.passive = 360;
    scanCfg.home_chan_dwell_time = 30;

    WiFi.scanDelete();
    scanStartSeq_ = WasherController::wifiScanDoneSeq();
    const esp_err_t err = esp_wifi_scan_start(&scanCfg, false);
    Serial.printf("[WiFiScan] esp_wifi_scan_start attempt %u -> %s (0x%x)\n",
                  static_cast<unsigned>(wifiScanStartRetries_ + 1),
                  esp_err_to_name(err),
                  static_cast<unsigned>(err));
    if (err != ESP_OK) {
      if (wifiScanStartRetries_ < 12) {
        ++wifiScanStartRetries_;
        if (wifiScanStartRetries_ == 5 && err == ESP_ERR_WIFI_STATE) {
          Serial.println("[WiFiScan] STA still busy at retry #5 -> issuing single esp_wifi_disconnect()");
          esp_wifi_disconnect();
        }
        nextWifiScanPollAt_ = now + 250U;
        return;
      }
      Serial.printf("[WiFiScan] esp_wifi_scan_start failed after 12 retries: %s (0x%x)\n",
                    esp_err_to_name(err),
                    static_cast<unsigned>(err));
      wifiScanPendingStart_ = false;
      wifiScanStartRetries_ = 0;
      scanAbortRetries_ = 0;
      scanningActive_ = false;
      esp_wifi_scan_stop();
      WiFi.scanDelete();
      populateWifiScanResults(0);
      return;
    }

    wifiScanPendingStart_ = false;
    wifiScanStartRetries_ = 0;
    wifiScanStartedAt_ = now;
    nextWifiScanPollAt_ = now + 150U;
    return;
  }

  nextWifiScanPollAt_ = now + 120U;

  uint32_t doneSeq = WasherController::wifiScanDoneSeq();
  bool eventDone = (doneSeq != scanStartSeq_);
  if (!eventDone) {
    const int16_t fallbackCount = WiFi.scanComplete();
    if (fallbackCount >= 0) {
      doneSeq = WasherController::wifiScanDoneSeq();
      if (doneSeq != scanStartSeq_) {
        eventDone = true;
      } else if (fallbackCount > 0) {
        Serial.printf("[WiFiScan] async scan done via WiFi.scanComplete fallback: count=%d elapsed=%lums\n",
                      static_cast<int>(fallbackCount),
                      static_cast<unsigned long>(now - wifiScanStartedAt_));
        scanningActive_ = false;
        scanAbortRetries_ = 0;
        populateWifiScanResults(fallbackCount);
        WiFi.scanDelete();
        return;
      }
    }
    if (!eventDone) {
      if (now - wifiScanStartedAt_ >= 12000U) {
        Serial.println("[WiFiScan] async scan timed out (12s)");
        scanningActive_ = false;
        scanAbortRetries_ = 0;
        esp_wifi_scan_stop();
        WiFi.scanDelete();
        populateWifiScanResults(0);
      }
      return;
    }
  }

  const uint32_t doneStatus = WasherController::wifiScanDoneStatus();
  const uint8_t doneNum = WasherController::wifiScanDoneNum();
  int16_t count = WiFi.scanComplete();
  Serial.printf("[WiFiScan] async scan done: seq=%lu status=%lu num=%u count=%d elapsed=%lums\n",
                static_cast<unsigned long>(doneSeq),
                static_cast<unsigned long>(doneStatus),
                static_cast<unsigned>(doneNum),
                static_cast<int>(count),
                static_cast<unsigned long>(now - wifiScanStartedAt_));

  if (doneStatus != 0) {
    esp_wifi_scan_stop();
    WiFi.scanDelete();
    if (scanAbortRetries_ < 2) {
      ++scanAbortRetries_;
      Serial.printf("[WiFiScan] scan aborted (status=%lu), retrying (%u/2) in 250ms\n",
                    static_cast<unsigned long>(doneStatus),
                    static_cast<unsigned>(scanAbortRetries_));
      wifiScanPendingStart_ = true;
      wifiScanStartRetries_ = 0;
      nextWifiScanPollAt_ = now + 250U;
      return;
    }
    Serial.printf("[WiFiScan] scan aborted (status=%lu) after retries\n",
                  static_cast<unsigned long>(doneStatus));
    scanningActive_ = false;
    scanAbortRetries_ = 0;
    populateWifiScanResults(0);
    return;
  }

  scanningActive_ = false;
  scanAbortRetries_ = 0;
  if (count < 0) count = 0;
  populateWifiScanResults(count);
  WiFi.scanDelete();
}

void WasherView::populateWifiScanResults(int16_t count) {
  if (wifiScanSpinner_) lv_obj_add_flag(wifiScanSpinner_, LV_OBJ_FLAG_HIDDEN);
  if (!wifiScanList_) return;

  lv_obj_clean(wifiScanList_);
  lv_obj_clear_flag(wifiScanList_, LV_OBJ_FLAG_HIDDEN);

  int32_t rssis[32];
  bool securedFlags[32];
  uint16_t uniqueCount = 0;

  if (count > 0) {
    for (int16_t i = 0; i < count; ++i) {
      String ssid = WiFi.SSID(i);
      if (ssid.isEmpty()) continue;
      const int32_t rssi = WiFi.RSSI(i);
      const bool secured = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;

      // Deduplicate SSIDs, keeping the strongest RSSI
      bool found = false;
      for (uint16_t j = 0; j < uniqueCount; ++j) {
        if (scannedSsids_[j] == ssid) {
          found = true;
          if (rssi > rssis[j]) {
            rssis[j] = rssi;
            securedFlags[j] = secured;
          }
          break;
        }
      }
      if (!found) {
        if (uniqueCount < 32) {
          scannedSsids_[uniqueCount] = ssid;
          rssis[uniqueCount] = rssi;
          securedFlags[uniqueCount] = secured;
          ++uniqueCount;
        } else {
          uint16_t minIdx = 0;
          for (uint16_t j = 1; j < 32; ++j) {
            if (rssis[j] < rssis[minIdx]) minIdx = j;
          }
          if (rssi > rssis[minIdx]) {
            scannedSsids_[minIdx] = ssid;
            rssis[minIdx] = rssi;
            securedFlags[minIdx] = secured;
          }
        }
      }
    }

    // Sort by RSSI descending so closest/strongest WiFi appears at the top
    for (uint16_t i = 0; i + 1 < uniqueCount; ++i) {
      uint16_t best = i;
      for (uint16_t j = i + 1; j < uniqueCount; ++j) {
        if (rssis[j] > rssis[best]) best = j;
      }
      if (best != i) {
        String tmpSsid = scannedSsids_[i];
        scannedSsids_[i] = scannedSsids_[best];
        scannedSsids_[best] = tmpSsid;
        const int32_t tmpRssi = rssis[i];
        rssis[i] = rssis[best];
        rssis[best] = tmpRssi;
        const bool tmpSec = securedFlags[i];
        securedFlags[i] = securedFlags[best];
        securedFlags[best] = tmpSec;
      }
    }
  }

  scannedCount_ = uniqueCount;
  if (scannedCount_ == 0) {
    wifiScanStatusLabel_.text(shapeLaoText("ບໍ່ພົບເຄືອຂ່າຍ Wi-Fi ໃກ້ຄຽງ").c_str());
    wifiScanStatusLabel_.textColor(0xE85D55);
    wifiScanStatusLabel_.hidden(false);
    lv_obj_t* btn = lv_list_add_btn(wifiScanList_, NULL, shapeLaoText("ບໍ່ພົບເຄືອຂ່າຍ Wi-Fi ໃກ້ຄຽງ").c_str());
    lv_obj_set_style_text_font(btn, &notosanslao_shaped_20, 0);
    lv_obj_set_style_text_color(btn, lv_color_hex(0xE85D55), 0);
    return;
  }

  wifiScanStatusLabel_.hidden(true);
  for (uint16_t i = 0; i < scannedCount_; ++i) {
    const int32_t rssi = rssis[i];
    const bool secured = securedFlags[i];
    const char* sigBar = (rssi >= -60) ? "[||||] 100%" :
                         (rssi >= -70) ? "[||| ] 75%"  :
                         (rssi >= -80) ? "[||  ] 50%"  : "[|   ] 25%";

    String itemText = "  " + scannedSsids_[i] + "   " + sigBar + (secured ? "  [LOCK]" : "");
    lv_obj_t* btn = lv_list_add_btn(wifiScanList_, NULL, itemText.c_str());
    lv_obj_set_style_text_font(btn, &lv_font_montserrat_14, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x223446), 0);
    lv_obj_set_style_text_color(btn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(0x2D3E4F), 0);
    lv_obj_set_style_border_width(btn, 1, 0);
    lv_obj_set_style_radius(btn, 6, 0);
    lv_obj_set_style_pad_ver(btn, 8, 0);

    lv_obj_add_event_cb(btn, wifiListItemClicked, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<uintptr_t>(i)));
  }
}

void WasherView::wifiScanEvent(lv_event_t* event) {
  if (!instance_) return;
  if (instance_->listener_) instance_->listener_->beep(1);
  const uint8_t profile = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  instance_->startWifiScan(profile);
}

void WasherView::wifiListItemClicked(lv_event_t* event) {
  if (!instance_) return;
  if (instance_->listener_) instance_->listener_->beep(1);
  instance_->scanningActive_ = false;
  instance_->wifiScanPendingStart_ = false;
  instance_->wifiScanStartRetries_ = 0;
  instance_->scanAbortRetries_ = 0;
  esp_wifi_scan_stop();
  WiFi.scanDelete();
  uintptr_t idx = reinterpret_cast<uintptr_t>(lv_event_get_user_data(event));
  String selectedSsid = "";
  if (idx < instance_->scannedCount_) {
    selectedSsid = instance_->scannedSsids_[idx];
    if (instance_->scanTargetProfile_ == 0 && instance_->wifiSsidInput_) {
      lv_textarea_set_text(instance_->wifiSsidInput_, selectedSsid.c_str());
      if (instance_->wifiSwitch_[0]) lv_obj_add_state(instance_->wifiSwitch_[0], LV_STATE_CHECKED);
    } else if (instance_->scanTargetProfile_ == 1 && instance_->wifiSsid2Input_) {
      lv_textarea_set_text(instance_->wifiSsid2Input_, selectedSsid.c_str());
      if (instance_->wifiSwitch_[1]) lv_obj_add_state(instance_->wifiSwitch_[1], LV_STATE_CHECKED);
    }
  }
  instance_->show(Page::Settings);
  if (!selectedSsid.isEmpty()) {
    instance_->setWifiStatus(String("ເລືອກ ") + selectedSsid + " ແລ້ວ — ກະລຸນາໃສ່ລະຫັດຜ່ານ ແລ້ວກົດ ເຊື່ອມຕໍ່");
  }
}

void WasherView::wifiScanBackClicked(washerui::Object&, void*) {
  if (instance_ && instance_->listener_) instance_->listener_->beep(1);
  if (instance_) {
    instance_->scanningActive_ = false;
    instance_->wifiScanPendingStart_ = false;
    instance_->wifiScanStartRetries_ = 0;
    instance_->scanAbortRetries_ = 0;
    esp_wifi_scan_stop();
    WiFi.scanDelete();
    if (instance_->listener_) instance_->listener_->onWifiScanEnded();
    instance_->show(Page::Settings);
  }
}

void WasherView::wifiRescanClicked(washerui::Object&, void*) {
  if (instance_ && instance_->listener_) instance_->listener_->beep(1);
  if (instance_) instance_->startWifiScan(instance_->scanTargetProfile_);
}

void WasherView::wifiSwitchEvent(lv_event_t* event) {
  if (!instance_) return;
  if (instance_->listener_) instance_->listener_->beep(1);
  const uint8_t profile = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  bool state = lv_obj_has_state(lv_event_get_target(event), LV_STATE_CHECKED);
  if (profile == 0) instance_->settings_->wifiEnabled1 = state;
  else instance_->settings_->wifiEnabled2 = state;
  instance_->settings_->save();
}

void WasherView::setActiveWifi(uint8_t profile, bool connected, const String& ssid, const String& ip) {
  static bool initialized = false;
  static uint8_t lastProfile = 0xFF;
  static bool lastConnected = false;
  static String lastSsid = "";
  static String lastIp = "";

  if (initialized && lastProfile == profile && lastConnected == connected && lastSsid == ssid && lastIp == ip) {
    return;
  }
  const bool wasConnected = lastConnected;
  initialized = true;
  lastProfile = profile;
  lastConnected = connected;
  lastSsid = ssid;
  lastIp = ip;

  if (wifiBadge_[0]) {
    bool active1 = connected && profile == 0;
    lv_label_set_text(wifiBadge_[0], active1 ? "ONLINE" : "OFFLINE");
    lv_obj_set_style_text_color(wifiBadge_[0], lv_color_hex(active1 ? 0x20A765 : 0x8A9BA8), 0);
  }
  if (wifiBadge_[1]) {
    bool active2 = connected && profile == 1;
    lv_label_set_text(wifiBadge_[1], active2 ? "ONLINE" : "OFFLINE");
    lv_obj_set_style_text_color(wifiBadge_[1], lv_color_hex(active2 ? 0x20A765 : 0x8A9BA8), 0);
  }
  if (wifiStatusLabel_) {
    if (connected && !ssid.isEmpty()) {
      String text = "ເຊື່ອມຕໍ່: " + (profile == 0 ? String("WiFi 1") : String("WiFi 2")) + " (" + ssid + ") IP: " + ip;
      lv_label_set_text(wifiStatusLabel_, shapeLaoText(text.c_str()).c_str());
      lv_obj_set_style_text_color(wifiStatusLabel_, lv_color_hex(0x20A765), 0);
    } else if (wasConnected && !connected) {
      lv_label_set_text(wifiStatusLabel_, shapeLaoText("ສະຖານະ: ບໍ່ໄດ້ເຊື່ອມຕໍ່ (Offline)").c_str());
      lv_obj_set_style_text_color(wifiStatusLabel_, lv_color_hex(0xE85D55), 0);
    }
  }
}

void WasherView::wifiPassToggleEvent(lv_event_t* event) {
  if (!instance_) return;
  if (instance_->listener_) instance_->listener_->beep(1);
  const uint8_t idx = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  lv_obj_t* targetInput = (idx == 0) ? instance_->wifiPasswordInput_ : ((idx == 1) ? instance_->wifiPassword2Input_ : instance_->mqttPassInput_);
  if (!targetInput) return;

  bool isPass = lv_textarea_get_password_mode(targetInput);
  lv_textarea_set_password_mode(targetInput, !isPass);
  if (instance_->activeTargetTextArea_ == targetInput && instance_->keyboardPreviewInput_) {
    lv_textarea_set_password_mode(instance_->keyboardPreviewInput_, !isPass);
  }
}

void WasherView::brightnessEvent(lv_event_t*) {
  if (!instance_) return;
  const uint8_t value = lv_slider_get_value(instance_->brightnessSlider_);
  instance_->settings_->brightness = value;
  washerui::App.brightness(value);
  lv_label_set_text_fmt(instance_->brightnessValue_, "%u", value);
}

void WasherView::brightnessStepEvent(lv_event_t* event) {
  if (!instance_ || !instance_->settings_) return;
  const int diff = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
  int val = static_cast<int>(instance_->settings_->brightness) + diff;
  if (val < 10) val = 10;
  if (val > 255) val = 255;
  instance_->settings_->brightness = static_cast<uint8_t>(val);
  if (instance_->brightnessSlider_) lv_slider_set_value(instance_->brightnessSlider_, val, LV_ANIM_OFF);
  if (instance_->brightnessValue_) lv_label_set_text_fmt(instance_->brightnessValue_, "%d", val);
  washerui::App.brightness(instance_->settings_->brightness);
  if (instance_->listener_) instance_->listener_->beep(1);
}

void WasherView::volumeEvent(lv_event_t* event) {
  if (!instance_ || !instance_->settings_ || !instance_->volumeSlider_) return;
  const lv_event_code_t code = lv_event_get_code(event);
  if (code == LV_EVENT_VALUE_CHANGED || code == LV_EVENT_RELEASED) {
    int val = lv_slider_get_value(instance_->volumeSlider_);
    if (val < 0) val = 0;
    if (val > 100) val = 100;
    instance_->settings_->volume = static_cast<uint8_t>(val);
    if (instance_->volumeValue_) lv_label_set_text_fmt(instance_->volumeValue_, "%d%%", val);
    washerui::App.volume(instance_->settings_->volume);
    if (code == LV_EVENT_RELEASED && instance_->listener_) {
      instance_->listener_->beep(1);
    }
  }
}

void WasherView::volumeStepEvent(lv_event_t* event) {
  if (!instance_ || !instance_->settings_) return;
  const int diff = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
  int val = static_cast<int>(instance_->settings_->volume) + diff;
  if (val < 0) val = 0;
  if (val > 100) val = 100;
  instance_->settings_->volume = static_cast<uint8_t>(val);
  if (instance_->volumeSlider_) lv_slider_set_value(instance_->volumeSlider_, val, LV_ANIM_OFF);
  if (instance_->volumeValue_) lv_label_set_text_fmt(instance_->volumeValue_, "%d%%", val);
  washerui::App.volume(instance_->settings_->volume);
  if (instance_->listener_) instance_->listener_->beep(1);
}

void WasherView::updateRotationUi() {
  if (!settings_) return;
  const bool flipped = settings_->screenFlipped;
  if (rotationValue_) {
    lv_label_set_text(rotationValue_, flipped ? "180°" : "0°");
    lv_obj_set_style_text_color(rotationValue_, lv_color_hex(flipped ? 0xD97706 : 0x0A5C9E), 0);
  }
  if (rotateNormalBtn_) {
    lv_obj_set_style_bg_color(rotateNormalBtn_, lv_color_hex(!flipped ? 0x0EA5E9 : 0x263746), 0);
    lv_obj_set_style_border_width(rotateNormalBtn_, !flipped ? 2 : 1, 0);
    lv_obj_set_style_border_color(rotateNormalBtn_, lv_color_hex(!flipped ? 0xBAE6FD : 0x475569), 0);
  }
  if (rotateFlipBtn_) {
    lv_obj_set_style_bg_color(rotateFlipBtn_, lv_color_hex(flipped ? 0xD97706 : 0x263746), 0);
    lv_obj_set_style_border_width(rotateFlipBtn_, flipped ? 2 : 1, 0);
    lv_obj_set_style_border_color(rotateFlipBtn_, lv_color_hex(flipped ? 0xFDE047 : 0x475569), 0);
  }
}

void WasherView::screenRotationEvent(lv_event_t* event) {
  if (!instance_ || !instance_->settings_) return;
  const bool targetFlipped = (reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)) != 0);
  if (instance_->settings_->screenFlipped != targetFlipped) {
    instance_->settings_->saveScreenFlip(targetFlipped);
    washerui::App.rotation180(targetFlipped);
  }
  instance_->updateRotationUi();
  if (instance_->listener_) instance_->listener_->beep(1);
}

void WasherView::wifiConnectEvent(lv_event_t* event) {
  if (!instance_ || !instance_->listener_) return;
  if (instance_->activeTargetTextArea_ && instance_->keyboardPreviewInput_) {
    const char* txt = lv_textarea_get_text(instance_->keyboardPreviewInput_);
    lv_textarea_set_text(instance_->activeTargetTextArea_, txt ? txt : "");
    if (instance_->keyboard_) lv_obj_add_flag(instance_->keyboard_, LV_OBJ_FLAG_HIDDEN);
    if (instance_->keyboardPreviewCont_) lv_obj_add_flag(instance_->keyboardPreviewCont_, LV_OBJ_FLAG_HIDDEN);
    instance_->activeTargetTextArea_ = nullptr;
  }
  const uint8_t profile = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  if (profile < 2 && instance_->wifiSwitch_[profile]) {
    lv_obj_add_state(instance_->wifiSwitch_[profile], LV_STATE_CHECKED);
  }
  instance_->settings_->wifiSsid = lv_textarea_get_text(instance_->wifiSsidInput_);
  instance_->settings_->wifiPassword = lv_textarea_get_text(instance_->wifiPasswordInput_);
  instance_->settings_->wifiSsid2 = lv_textarea_get_text(instance_->wifiSsid2Input_);
  instance_->settings_->wifiPassword2 = lv_textarea_get_text(instance_->wifiPassword2Input_);
  if (instance_->wifiSwitch_[0]) instance_->settings_->wifiEnabled1 = lv_obj_has_state(instance_->wifiSwitch_[0], LV_STATE_CHECKED);
  if (instance_->wifiSwitch_[1]) instance_->settings_->wifiEnabled2 = lv_obj_has_state(instance_->wifiSwitch_[1], LV_STATE_CHECKED);
  instance_->settings_->save();
  const String& ssid = profile ? instance_->settings_->wifiSsid2 : instance_->settings_->wifiSsid;
  const String& password = profile ? instance_->settings_->wifiPassword2 : instance_->settings_->wifiPassword;
  instance_->listener_->onWifiConnectRequested(profile, ssid, password);
}

void WasherView::saveSettings() {
  if (editingVendingValue_ && keyboardPreviewInput_) {
    const char* txt = lv_textarea_get_text(keyboardPreviewInput_);
    editingVendingValue_ = false;
    applyVendingKeyboardValue(txt ? txt : "");
  }
  if (activeTargetTextArea_ && keyboardPreviewInput_) {
    const char* txt = lv_textarea_get_text(keyboardPreviewInput_);
    lv_textarea_set_text(activeTargetTextArea_, txt ? txt : "");
  }
  settings_->terminalId = lv_textarea_get_text(terminalInput_);
  settings_->terminalId.trim();
  if (settings_->terminalId.isEmpty()) settings_->terminalId = "WASHER001";
  if (mqttHostInput_) {
    settings_->mqttHost = lv_textarea_get_text(mqttHostInput_);
    settings_->mqttHost.trim();
    if (settings_->mqttHost.isEmpty()) settings_->mqttHost = config::MqttHost;
  }
  if (mqttPortInput_) {
    int p = String(lv_textarea_get_text(mqttPortInput_)).toInt();
    settings_->mqttPort = (p > 0 && p <= 65535) ? static_cast<uint16_t>(p) : config::MqttPort;
  }
  if (mqttUserInput_) {
    settings_->mqttUser = lv_textarea_get_text(mqttUserInput_);
    settings_->mqttUser.trim();
  }
  if (mqttPassInput_) {
    settings_->mqttPassword = lv_textarea_get_text(mqttPassInput_);
  }
  String pin = lv_textarea_get_text(pinInput_);
  pin.trim();
  if (pin.length() >= 4 && pin != "1234" && pin != "0000") settings_->settingsPin = pin;
  else if (settings_->settingsPin.length() < 4 || settings_->settingsPin == "1234" || settings_->settingsPin == "0000") settings_->settingsPin = "8998";
  settings_->wifiSsid = lv_textarea_get_text(wifiSsidInput_);
  settings_->wifiPassword = lv_textarea_get_text(wifiPasswordInput_);
  settings_->wifiSsid2 = lv_textarea_get_text(wifiSsid2Input_);
  settings_->wifiPassword2 = lv_textarea_get_text(wifiPassword2Input_);
  if (wifiSwitch_[0]) settings_->wifiEnabled1 = lv_obj_has_state(wifiSwitch_[0], LV_STATE_CHECKED);
  if (wifiSwitch_[1]) settings_->wifiEnabled2 = lv_obj_has_state(wifiSwitch_[1], LV_STATE_CHECKED);
  settings_->brightness = lv_slider_get_value(brightnessSlider_);
  if (volumeSlider_) settings_->volume = lv_slider_get_value(volumeSlider_);
  for (uint8_t i = 0; i < 4; ++i) {
    if (timeDropdown_[i]) {
      uint16_t selDur = lv_dropdown_get_selected(timeDropdown_[i]) + 1;
      if (deviceMode_ == MODE_DRYER) {
        settings_->dryerDurationMinutes[i] = selDur;
      } else if (deviceMode_ == MODE_SINGLE_DRYER) {
        if (i < 2) settings_->singleDryerDurationMinutes[i] = selDur;
      } else {
        settings_->durationMinutes[i] = selDur;
      }
    }
  }
  settings_->save();
  if (deviceMode_ == MODE_DRYER) {
    refreshDryerCabinetUi(0, true);
    refreshDryerCabinetUi(1, true);
  } else if (deviceMode_ == MODE_SINGLE_DRYER) {
    refreshSingleDryerUi(true);
  }
  washerui::App.brightness(settings_->brightness);
  washerui::App.volume(settings_->volume);
  washerui::App.rotation180(settings_->screenFlipped);
  if (keyboard_) lv_obj_add_flag(keyboard_, LV_OBJ_FLAG_HIDDEN);
  if (keyboardPreviewCont_) lv_obj_add_flag(keyboardPreviewCont_, LV_OBJ_FLAG_HIDDEN);
  activeTargetTextArea_ = nullptr;

  if (saveBackdrop_) {
    lv_obj_clear_flag(saveBackdrop_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(saveBackdrop_);
  }
  if (saveModal_) {
    if (saveModalBar_) lv_bar_set_value(saveModalBar_, 100, LV_ANIM_OFF);
    lv_obj_clear_flag(saveModal_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(saveModal_);
    triggerPopupBounce(saveModal_);
    saveModalHideAt_ = millis() + 1500;
  }
  Serial.printf("[SETTINGS] saved: TID=%s, pulses=[%u,%u,%u], durations=[%u,%u,%u]\n",
                settings_->terminalId.c_str(),
                settings_->pulseCount[0], settings_->pulseCount[1], settings_->pulseCount[2],
                settings_->durationMinutes[0], settings_->durationMinutes[1], settings_->durationMinutes[2]);

  if (listener_) listener_->onSettingsSaved();
}
