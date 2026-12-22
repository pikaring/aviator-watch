// Aviator: 機械式パイロットウォッチ風のウォッチフェイス（Pebble Round 2 / gabbro、260×260）。
// 左に UTC の24時間計、右に太陽と月（月相）、上にコンパス帯、下に燃料計風の電池残量を置く。
#include <pebble.h>

#define CX 130
#define CY 130
#define PI_F 3.14159265f

#define PERSIST_LAT 1
#define PERSIST_LON 2
#define PERSIST_SECONDS 3
#define PERSIST_COMPASS 4
#define DEFAULT_LAT 418000   // 函館（緯度・経度 × 10000）
#define DEFAULT_LON 1407300

// 色（64色パレット）
#define C_LUME   GColorMintGreen     // 夜光
#define C_ORANGE GColorOrange
#define C_GREY   GColorLightGray
#define C_PANEL  GColorDarkGray
#define C_TEAL   GColorTiffanyBlue
#define C_RED    GColorRed
#define C_NAVY   GColorOxfordBlue
#define C_NAVY2  GColorDukeBlue

static Window *s_window;
static Layer *s_layer;
static GFont s_f_num, s_f_brand, s_f_small, s_f_tiny, s_f_date, s_f_day;

static struct tm s_local;
static time_t s_utc;
static bool s_show_seconds = true, s_show_compass = true;
static int s_heading = -1;         // 度。-1 は未取得
static int s_battery = 100;
static int32_t s_lat = DEFAULT_LAT, s_lon = DEFAULT_LON;

// ---------- 小さな道具 ----------
static int32_t ang(int32_t deg10) {  // 0.1° → Pebble の角度
  return TRIG_MAX_ANGLE * deg10 / 3600;
}

static GPoint polar(GPoint c, int r10, int32_t a) {  // r10 は 0.1px 単位
  return GPoint(c.x + r10 * sin_lookup(a) / TRIG_MAX_RATIO / 10, c.y - r10 * cos_lookup(a) / TRIG_MAX_RATIO / 10);
}

static void radial(GContext *ctx, GPoint c, int r_out, int width, int deg_from, int deg_to, GColor color) {
  graphics_context_set_fill_color(ctx, color);
  graphics_fill_radial(ctx, GRect(c.x - r_out, c.y - r_out, r_out * 2 + 1, r_out * 2 + 1), GOvalScaleModeFitCircle,
                       width, DEG_TO_TRIGANGLE(deg_from), DEG_TO_TRIGANGLE(deg_to));
}

static void tick(GContext *ctx, GPoint c, int r1_10, int r2_10, int32_t a, int width, GColor color) {
  graphics_context_set_stroke_color(ctx, color);
  graphics_context_set_stroke_width(ctx, width);
  graphics_draw_line(ctx, polar(c, r1_10, a), polar(c, r2_10, a));
}

// 文字を中心 (x, y) に置く。font_top は字の上の余白（フォントごとに違う）
static void text_at(GContext *ctx, const char *s, GFont font, int x, int y, int h, int font_top, GColor color) {
  graphics_context_set_text_color(ctx, color);
  graphics_draw_text(ctx, s, font, GRect(x - 60, y - h / 2 - font_top, 120, h + font_top + 4), GTextOverflowModeFill,
                     GTextAlignmentCenter, NULL);
}

// 字間をあけて中心 (x, y) に置く（ASCII のみ）
static void spaced_at(GContext *ctx, const char *s, GFont font, int x, int y, int h, int font_top, int gap,
                      GColor color) {
  int widths[24], total = 0, n = 0;
  char ch[2] = {0, 0};
  for (; s[n] && n < 24; n++) {
    ch[0] = s[n];
    widths[n] = graphics_text_layout_get_content_size(ch, font, GRect(0, 0, 40, 40), GTextOverflowModeFill,
                                                      GTextAlignmentLeft).w;
    total += widths[n] + (n ? gap : 0);
  }
  int left = x - total / 2;
  graphics_context_set_text_color(ctx, color);
  for (int i = 0; i < n; i++) {
    ch[0] = s[i];
    graphics_draw_text(ctx, ch, font, GRect(left, y - h / 2 - font_top, widths[i] + 4, h + font_top + 4),
                       GTextOverflowModeFill, GTextAlignmentLeft, NULL);
    left += widths[i] + gap;
  }
}

// ---------- 太陽と月の計算 ----------
static float fsin(float rad) {
  return (float)sin_lookup((int32_t)(rad / (2 * PI_F) * TRIG_MAX_ANGLE)) / TRIG_MAX_RATIO;
}
static float fcos(float rad) {
  return (float)cos_lookup((int32_t)(rad / (2 * PI_F) * TRIG_MAX_ANGLE)) / TRIG_MAX_RATIO;
}
static float fsqrt(float x) {
  if (x <= 0) return 0;
  float r = x > 1 ? x : 1;
  for (int i = 0; i < 20; i++) r = (r + x / r) / 2;
  return r;
}

// 角度を 0〜360 にそろえる
static float wrap360(float d) {
  const int k = (int)(d / 360);
  d -= 360.0f * k;
  return d < 0 ? d + 360 : d;
}
static float fatan2(float y, float x) {  // 度で返す（-180〜180）
  const float m = (y < 0 ? -y : y) > (x < 0 ? -x : x) ? (y < 0 ? -y : y) : (x < 0 ? -x : x);
  if (m == 0) return 0;
  const int32_t a = atan2_lookup((int16_t)(y / m * 30000), (int16_t)(x / m * 30000));
  const float d = (float)a * 360 / TRIG_MAX_ANGLE;
  return d > 180 ? d - 360 : d;
}
static float fasin(float x) {  // 度
  return fatan2(x, fsqrt(1 - x * x));
}
#define RAD(d) ((d) * PI_F / 180)

typedef struct {
  float alt, az;  // 高度と方位（度。方位は北0・東90）
} SkyPos;

static SkyPos s_sun_pos, s_moon_pos;
static int s_sky_min = -1;  // 位置を計算した分（その日の0時から）

// 黄経・黄緯（度）から、いまの観測地での高度・方位を求める
static SkyPos to_horizon(float lon_ecl, float lat_ecl, float d) {
  const float e = RAD(23.439f), l = RAD(lon_ecl), b = RAD(lat_ecl);
  const float ra = fatan2(fsin(l) * fcos(e) - fsin(b) / fcos(b) * fsin(e), fcos(l));
  const float dec = fasin(fsin(b) * fcos(e) + fcos(b) * fsin(e) * fsin(l));
  const float lst = wrap360(280.16f + 360.9856235f * d + s_lon / 10000.0f);
  const float h = RAD(wrap360(lst - ra)), phi = RAD(s_lat / 10000.0f), dr = RAD(dec);
  SkyPos p;
  p.alt = fasin(fsin(phi) * fsin(dr) + fcos(phi) * fcos(dr) * fcos(h));
  p.az = wrap360(fatan2(fsin(h), fcos(h) * fsin(phi) - fsin(dr) / fcos(dr) * fcos(phi)) + 180);
  return p;
}

// 太陽と月のいまの位置（誤差は1度ほどの簡易式）
static void calc_sky(void) {
  s_sky_min = s_local.tm_hour * 60 + s_local.tm_min;
  const float d = (float)((int32_t)(s_utc - 946728000)) / 86400;  // 2000-01-01 12:00 UTC からの日数
  const float g = RAD(wrap360(357.528f + 0.9856003f * d));
  const float sun_lon = wrap360(280.460f + 0.9856474f * d) + 1.915f * fsin(g) + 0.020f * fsin(2 * g);
  s_sun_pos = to_horizon(sun_lon, 0, d);
  const float L = wrap360(218.316f + 13.176396f * d), M = RAD(wrap360(134.963f + 13.064993f * d));
  const float F = RAD(wrap360(93.272f + 13.229350f * d));
  s_moon_pos = to_horizon(L + 6.289f * fsin(M), 5.128f * fsin(F), d);
}

static bool is_day(void) {
  return s_sun_pos.alt > -0.833f;
}

// 月齢（日 × 100）。2000-01-06 18:14 UTC の新月から数える
static int moon_age100(void) {
  const int64_t since = (int64_t)s_utc - 947182440;
  const int64_t period = 2551443;  // 29.53059 日（秒）
  int64_t r = since % period;
  if (r < 0) r += period;
  return (int)(r * 100 / 86400);
}

// ---------- 文字盤 ----------
static void draw_dial(GContext *ctx) {
  const GPoint c = GPoint(CX, CY);
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, GRect(0, 0, 260, 260), 0, GCornerNone);
  radial(ctx, c, 129, 3, 0, 360, GColorDarkGray);  // ケース
  graphics_context_set_stroke_color(ctx, GColorDarkGray);
  graphics_context_set_stroke_width(ctx, 1);
  graphics_draw_circle(ctx, c, 121);
  for (int i = 0; i < 60; i++) {
    if (i % 5 == 0) tick(ctx, c, 1140, 1200, ang(i * 60), 3, GColorWhite);
    else tick(ctx, c, 1170, 1200, ang(i * 60), 1, C_GREY);
  }
}

static void draw_numerals(GContext *ctx) {
  static const char *labels[] = {"", "1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11"};  // 3と9はサブダイヤルの下に半分隠れる
  for (int h = 1; h < 12; h++) {
    if (!labels[h][0]) continue;
    const GPoint p = polar(GPoint(CX, CY), h % 6 == 3 ? 985 : 870, ang(h * 300));  // 3と9は外へ出し、半分見せる
    text_at(ctx, labels[h], s_f_num, p.x, p.y, 22, 7, GColorWhite);
  }
  // 12時の三角と、両脇の点
  const GPoint top = GPoint(CX, CY - 97), bl = GPoint(CX - 9, CY - 79), br = GPoint(CX + 9, CY - 79);
  GPoint tri[3] = {top, br, bl};
  GPath path = {.num_points = 3, .points = tri, .rotation = 0, .offset = GPointZero};
  graphics_context_set_fill_color(ctx, C_LUME);
  gpath_draw_filled(ctx, &path);
  graphics_context_set_stroke_color(ctx, GColorWhite);
  graphics_context_set_stroke_width(ctx, 1);
  gpath_draw_outline(ctx, &path);
  for (int s = -1; s <= 1; s += 2) {
    const GPoint d = polar(GPoint(CX, CY), 880, ang(s * 135));
    graphics_context_set_fill_color(ctx, C_LUME);
    graphics_fill_circle(ctx, d, 4);
    graphics_draw_circle(ctx, d, 4);
  }
}

// 上弧のコンパス帯。方位が中央の指標の下に来るよう、目盛りがすべる
static void draw_compass(GContext *ctx) {
  const GPoint c = GPoint(CX, CY);
  radial(ctx, c, 113, 13, -54, 54, C_PANEL);
  static const char *names[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
  const int hdg = s_heading < 0 ? 0 : s_heading;
  const GColor dim = s_heading < 0 ? C_GREY : GColorWhite;
  for (int h = 0; h < 360; h += 15) {
    const int rel = ((h - hdg + 540) % 360) - 180;
    if (rel > 50 || rel < -50) continue;
    const int32_t a2 = ang(rel * 62 / 10);  // 帯は 0.62 倍に縮める
    if (h % 45 == 0) tick(ctx, c, 1010, 1050, a2, 2, dim);
    else tick(ctx, c, 1010, 1035, a2, 1, C_GREY);
    if (h % 45 == 0 && rel <= 48 && rel >= -48) {
      const GPoint p = polar(c, 1105 + 15, a2);
      text_at(ctx, names[h / 45], s_f_tiny, p.x, p.y, 9, 3,
              s_heading >= 0 && rel == 0 ? C_ORANGE : dim);
    }
  }
  // 中央の指標
  GPoint tri[3] = {GPoint(CX - 4, CY - 101), GPoint(CX + 4, CY - 101), GPoint(CX, CY - 96)};
  GPath path = {.num_points = 3, .points = tri, .rotation = 0, .offset = GPointZero};
  graphics_context_set_fill_color(ctx, C_ORANGE);
  gpath_draw_filled(ctx, &path);
  char buf[16];
  if (s_heading < 0) snprintf(buf, sizeof(buf), "HDG ---");
  else snprintf(buf, sizeof(buf), "HDG %03d", s_heading);
  text_at(ctx, buf, s_f_tiny, CX, 60, 9, 3, C_GREY);
}

// 下弧の燃料計（電池残量）。左端が E、右端が F
static void draw_fuel(GContext *ctx) {
  const GPoint c = GPoint(CX, CY);
  radial(ctx, c, 113, 13, 126, 234, C_PANEL);
  const int pct = s_battery;
  const int fill_from = 234 - pct * 108 / 100;
  const int red_end = 234 - 15 * 108 / 100;
  if (pct <= 15) {
    radial(ctx, c, 110, 7, fill_from, 234, C_RED);
  } else {
    radial(ctx, c, 110, 7, red_end, 234, C_RED);
    radial(ctx, c, 110, 7, fill_from, red_end, C_TEAL);
  }
  for (int i = 0; i <= 10; i++) {
    const bool major = i % 5 == 0;
    tick(ctx, c, 1010, major ? 1050 : 1035, ang(2340 - i * 108), major ? 2 : 1, major ? GColorWhite : C_GREY);
  }
  GPoint p = polar(c, 1110, ang(2340 + 40));
  text_at(ctx, "E", s_f_tiny, p.x, p.y, 9, 3, C_RED);
  p = polar(c, 1110, ang(1800));
  text_at(ctx, "1/2", s_f_tiny, p.x, p.y + 4, 9, 3, GColorWhite);
  p = polar(c, 1110, ang(1260 - 40));
  text_at(ctx, "F", s_f_tiny, p.x, p.y, 9, 3, GColorWhite);
}

// 左のサブダイヤル: UTC の24時間計（0 が上）
static void draw_utc(GContext *ctx) {
  const GPoint c = GPoint(68, 130);
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_circle(ctx, c, 33);
  graphics_context_set_stroke_color(ctx, C_GREY);
  graphics_context_set_stroke_width(ctx, 1);
  graphics_draw_circle(ctx, c, 33);
  graphics_context_set_stroke_color(ctx, C_PANEL);
  graphics_draw_circle(ctx, c, 29);
  for (int h = 0; h < 24; h++) {
    if (h % 6 == 0) tick(ctx, c, 240, 290, ang(h * 150), 2, GColorWhite);
    else tick(ctx, c, 260, 290, ang(h * 150), 1, C_GREY);
  }
  static const char *nums[] = {"0", "6", "12", "18"};
  for (int i = 0; i < 4; i++) {
    const GPoint p = polar(c, 175, ang(i * 900));
    text_at(ctx, nums[i], s_f_small, p.x, p.y, 10, 4, GColorWhite);
  }
  spaced_at(ctx, "UTC", s_f_tiny, c.x, c.y + 12, 9, 3, 1, C_GREY);
  struct tm *u = gmtime(&s_utc);
  const int32_t a = ang((u->tm_hour * 60 + u->tm_min) * 150 / 60);
  graphics_context_set_antialiased(ctx, false);  // 細い線を色にじみなく
  tick(ctx, c, -60, 240, a, 3, C_ORANGE);
  graphics_context_set_antialiased(ctx, true);
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_circle(ctx, c, 3);
}

// 空の上の位置を、サブダイヤルの点に直す。北半球では南を向いた空（左が東、右が西）
static GPoint sky_point(GPoint c, SkyPos p) {
  float rel = p.az - (s_lat >= 0 ? 180 : 0);  // 正面からのずれ
  if (rel > 180) rel -= 360;
  if (rel < -180) rel += 360;
  if (s_lat < 0) rel = -rel;  // 北を向くと、東は右
  // 高さは sin の平方根で目盛る。冬の低い太陽（25°）でも、地平線から 18px ほど上に出る
  const float sn = fsin(RAD(p.alt));
  const float k = sn >= 0 ? fsqrt(sn) : -fsqrt(-sn);
  int x = (int)(rel / 180 * 26), y = 2 - (int)(k * 28);
  // 円盤の縁（半径28）からはみ出さないよう、中心へ寄せる
  const int r2 = x * x + y * y;
  if (r2 > 28 * 28) {
    const int r = (int)fsqrt((float)r2);
    x = x * 28 / r;
    y = y * 28 / r;
  }
  return GPoint(c.x + x, c.y + y);
}

// dim: 地平線の下。daytime: 太陽が出ているあいだ（昼の月は空になじむ淡い色にする）
static void draw_moon_disc(GContext *ctx, GPoint m, int r, bool dim, bool daytime) {
  const int age = moon_age100();
  const int32_t phase = (int32_t)((int64_t)age * TRIG_MAX_ANGLE / 2953);  // 0 新月 → 半周 満月
  const int32_t k = cos_lookup(phase);
  const bool right_lit = (phase < TRIG_MAX_ANGLE / 2) != (s_lat < 0);
  // 欠けた部分は塗らず、空の色を透かす。新月では輪郭線だけになる
  graphics_context_set_stroke_width(ctx, 1);
  graphics_context_set_stroke_color(ctx, dim ? GColorArmyGreen : daytime ? GColorPictonBlue : GColorPastelYellow);
  for (int y = -r; y <= r; y++) {
    const int w = (int)fsqrt((float)(r * r - y * y));
    const int t = w * k / TRIG_MAX_RATIO;
    const int l = right_lit ? t : -w, rr = right_lit ? w : -t;
    if (rr > l) graphics_draw_line(ctx, GPoint(m.x + l, m.y + y), GPoint(m.x + rr, m.y + y));
  }
  graphics_context_set_stroke_color(ctx, dim ? GColorDarkGray : daytime ? GColorVividCerulean : GColorLightGray);
  graphics_draw_circle(ctx, m, r);
}

static void draw_sun_disc(GContext *ctx, GPoint s, bool dim) {
  const GColor col = dim ? GColorWindsorTan : GColorYellow;
  graphics_context_set_fill_color(ctx, col);
  graphics_fill_circle(ctx, s, 4);
  for (int i = 0; i < 8; i++) tick(ctx, s, 60, 90, ang(i * 450), 1, col);
}

// 右のサブダイヤル: 地平線を引き、いまの太陽と月を方位と高さの位置に置く。沈んでいるときは地面の側に暗く出す
static void draw_sun_moon(GContext *ctx) {
  const GPoint c = GPoint(192, 130);
  const int hy = c.y + 2;  // 地平線
  if (s_sky_min != s_local.tm_hour * 60 + s_local.tm_min) calc_sky();
  const bool day = is_day();

  // 空と地面
  graphics_context_set_fill_color(ctx, day ? GColorCobaltBlue : C_NAVY);
  graphics_fill_circle(ctx, c, 33);
  graphics_context_set_fill_color(ctx, GColorBlack);
  for (int y = hy; y <= c.y + 33; y++) {
    const int dy = y - c.y;
    const int w = (int)fsqrt((float)(33 * 33 - dy * dy));
    graphics_fill_rect(ctx, GRect(c.x - w, y, w * 2 + 1, 1), 0, GCornerNone);
  }
  if (!day) {  // 夜は星
    uint32_t seed = 12345;
    for (int i = 0; i < 40; i++) {
      seed = seed * 1103515245u + 12345u;
      const int dx = (int)((seed >> 16) % 61) - 30;
      seed = seed * 1103515245u + 12345u;
      const int dy = (int)((seed >> 16) % 33) - 32;
      if (dx * dx + dy * dy > 30 * 30 || c.y + dy >= hy - 1) continue;
      graphics_context_set_stroke_color(ctx, i % 3 ? GColorWhite : GColorPastelYellow);
      graphics_draw_pixel(ctx, GPoint(c.x + dx, c.y + dy));
    }
  }
  // 地平線と方位
  graphics_context_set_stroke_color(ctx, GColorCeleste);
  graphics_context_set_stroke_width(ctx, 1);
  graphics_draw_line(ctx, GPoint(c.x - 32, hy), GPoint(c.x + 32, hy));
  const bool north = s_lat >= 0;
  text_at(ctx, north ? "E" : "W", s_f_tiny, c.x - 26, hy + 6, 9, 3, C_GREY);
  text_at(ctx, north ? "S" : "N", s_f_tiny, c.x, hy + 6, 9, 3, C_GREY);
  text_at(ctx, north ? "W" : "E", s_f_tiny, c.x + 26, hy + 6, 9, 3, C_GREY);

  // 月、そのあと太陽（重なったら太陽を上に）
  const GPoint mp = sky_point(c, s_moon_pos), sp = sky_point(c, s_sun_pos);
  draw_moon_disc(ctx, mp, 7, s_moon_pos.alt < 0, day);
  draw_sun_disc(ctx, sp, s_sun_pos.alt < -0.833f);

  graphics_context_set_stroke_color(ctx, GColorCadetBlue);
  graphics_draw_circle(ctx, c, 33);
  text_at(ctx, "SUN-MOON", s_f_tiny, c.x, c.y + 22, 9, 3, GColorCeleste);
}

static void draw_brand_and_date(GContext *ctx) {
  spaced_at(ctx, "AVIATOR", s_f_brand, CX, 84, 13, 4, 2, GColorWhite);
  spaced_at(ctx, "GMT CHRONOMETER", s_f_tiny, CX, 97, 9, 3, 1, C_GREY);
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_rect(ctx, GRect(102, 166, 56, 24), 3, GCornersAll);
  graphics_context_set_stroke_color(ctx, GColorDarkGray);
  graphics_context_set_stroke_width(ctx, 1);
  graphics_draw_line(ctx, GPoint(132, 169), GPoint(132, 186));
  char day[4], date[4];
  strftime(day, sizeof(day), "%a", &s_local);
  for (char *p = day; *p; p++) {
    if (*p >= 'a' && *p <= 'z') *p -= 'a' - 'A';
  }
  strftime(date, sizeof(date), "%d", &s_local);
  // 曜日と日付は、字の下端を183行目にそろえる
  text_at(ctx, day, s_f_day, 117, 179, 11, 4, GColorBlack);
  text_at(ctx, date, s_f_date, 145, 179, 14, 6, GColorBlack);
}

// 剣型の針: 先端、中心の左右、尾の4点
static void draw_hand(GContext *ctx, int32_t a, int len, int tail, int half_w, GColor fill) {
  const GPoint c = GPoint(CX, CY);
  const int32_t perp = a + TRIG_MAX_ANGLE / 4;
  GPoint pts[4] = {polar(c, len * 10, a), polar(c, half_w * 10, perp), polar(c, tail * 10, a + TRIG_MAX_ANGLE / 2),
                   polar(c, half_w * 10, perp + TRIG_MAX_ANGLE / 2)};
  GPath path = {.num_points = 4, .points = pts, .rotation = 0, .offset = GPointZero};
  graphics_context_set_fill_color(ctx, fill);
  gpath_draw_filled(ctx, &path);
  graphics_context_set_stroke_color(ctx, GColorWhite);
  graphics_context_set_stroke_width(ctx, 1);
  gpath_draw_outline(ctx, &path);
  // 黒い芯線で、明るい盤面の上でも針の向きが分かるようにする
  graphics_context_set_stroke_color(ctx, GColorBlack);
  graphics_draw_line(ctx, polar(c, len * 10 * 3 / 10, a), polar(c, len * 10 * 8 / 10, a));
}

static void draw_hands(GContext *ctx) {
  const GPoint c = GPoint(CX, CY);
  const int h = s_local.tm_hour % 12, m = s_local.tm_min, s = s_local.tm_sec;
  const int sec = s_show_seconds ? s : 0;
  draw_hand(ctx, ang((h * 60 + m) * 5 + sec / 12), 58, 13, 7, C_LUME);
  draw_hand(ctx, ang(m * 60 + sec), 88, 15, 5, C_LUME);
  if (s_show_seconds) {
    const int32_t sa = ang(s * 60);
    graphics_context_set_antialiased(ctx, false);
    tick(ctx, c, -220, 960, sa, 2, C_ORANGE);
    graphics_context_set_stroke_color(ctx, C_ORANGE);
    graphics_context_set_stroke_width(ctx, 2);
    graphics_draw_circle(ctx, polar(c, -200, sa), 5);
    graphics_context_set_antialiased(ctx, true);
  }
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_circle(ctx, c, 5);
  graphics_context_set_stroke_color(ctx, GColorWhite);
  graphics_context_set_stroke_width(ctx, 1);
  graphics_draw_circle(ctx, c, 5);
  graphics_context_set_fill_color(ctx, C_ORANGE);
  graphics_fill_circle(ctx, c, 2);
}

static void update_proc(Layer *layer, GContext *ctx) {
  graphics_context_set_antialiased(ctx, true);
  draw_dial(ctx);
  if (s_show_compass) draw_compass(ctx);
  draw_fuel(ctx);
  draw_numerals(ctx);
  draw_utc(ctx);
  draw_sun_moon(ctx);
  draw_brand_and_date(ctx);
  draw_hands(ctx);
}

// ---------- イベント ----------
static void tick_handler(struct tm *t, TimeUnits changed) {
  s_local = *t;
  s_utc = time(NULL);
  layer_mark_dirty(s_layer);
}

static void compass_handler(CompassHeadingData data) {
  int h = -1;
  if (data.compass_status != CompassStatusDataInvalid && data.compass_status != CompassStatusUnavailable) {
    h = TRIGANGLE_TO_DEG(TRIG_MAX_ANGLE - (int32_t)data.magnetic_heading) % 360;
  }
  if (h != s_heading) {
    s_heading = h;
    layer_mark_dirty(s_layer);
  }
}

static void battery_handler(BatteryChargeState state) {
  s_battery = state.charge_percent;
  layer_mark_dirty(s_layer);
}

static void subscribe_tick(void);

static void inbox_handler(DictionaryIterator *it, void *ctx) {
  Tuple *sec = dict_find(it, MESSAGE_KEY_SHOW_SECONDS), *cmp = dict_find(it, MESSAGE_KEY_SHOW_COMPASS);
  if (sec) {
    s_show_seconds = sec->value->int32 != 0;
    persist_write_bool(PERSIST_SECONDS, s_show_seconds);
    subscribe_tick();
  }
  if (cmp) {
    s_show_compass = cmp->value->int32 != 0;
    persist_write_bool(PERSIST_COMPASS, s_show_compass);
    compass_service_unsubscribe();
    if (s_show_compass) compass_service_subscribe(compass_handler);  // 隠すときはコンパスを止めて電池を節約
  }
  if (sec || cmp) layer_mark_dirty(s_layer);
  Tuple *lat = dict_find(it, MESSAGE_KEY_LATITUDE), *lon = dict_find(it, MESSAGE_KEY_LONGITUDE);
  if (!lat || !lon) return;
  s_lat = lat->value->int32;
  s_lon = lon->value->int32;
  persist_write_int(PERSIST_LAT, s_lat);
  persist_write_int(PERSIST_LON, s_lon);
  calc_sky();
  layer_mark_dirty(s_layer);
}

// 秒針を出さないときは1分ごとに書き換える
static void subscribe_tick(void) {
  tick_timer_service_unsubscribe();
  tick_timer_service_subscribe(s_show_seconds ? SECOND_UNIT : MINUTE_UNIT, tick_handler);
}

static void window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  s_layer = layer_create(layer_get_bounds(root));
  layer_set_update_proc(s_layer, update_proc);
  layer_add_child(root, s_layer);
}

static void window_unload(Window *window) {
  layer_destroy(s_layer);
}

static void init(void) {
  s_f_num = fonts_get_system_font(FONT_KEY_BITHAM_30_BLACK);
  s_f_brand = fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD);
  s_f_small = fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD);
  s_f_tiny = fonts_get_system_font(FONT_KEY_GOTHIC_09);
  s_f_date = fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD);
  s_f_day = fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD);
  if (persist_exists(PERSIST_LAT) && persist_exists(PERSIST_LON)) {
    s_lat = persist_read_int(PERSIST_LAT);
    s_lon = persist_read_int(PERSIST_LON);
  }
  if (persist_exists(PERSIST_SECONDS)) s_show_seconds = persist_read_bool(PERSIST_SECONDS);
  if (persist_exists(PERSIST_COMPASS)) s_show_compass = persist_read_bool(PERSIST_COMPASS);
  s_utc = time(NULL);
  s_local = *localtime(&s_utc);
  calc_sky();
  s_battery = battery_state_service_peek().charge_percent;

  s_window = window_create();
  window_set_background_color(s_window, GColorBlack);
  window_set_window_handlers(s_window, (WindowHandlers){.load = window_load, .unload = window_unload});
  window_stack_push(s_window, true);
  subscribe_tick();
  battery_state_service_subscribe(battery_handler);
  compass_service_set_heading_filter(DEG_TO_TRIGANGLE(2));
  if (s_show_compass) compass_service_subscribe(compass_handler);
  app_message_register_inbox_received(inbox_handler);
  app_message_open(64, 16);
}

static void deinit(void) {
  tick_timer_service_unsubscribe();
  battery_state_service_unsubscribe();
  compass_service_unsubscribe();
  window_destroy(s_window);
}

int main(void) {
  init();
  app_event_loop();
  deinit();
}
