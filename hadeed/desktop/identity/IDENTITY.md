# C11 identity / هوية C11

Status: draft v0.1, 2026-12-15. Tokens: `tokens/c11.tokens.json` (DTCG Format Module 2025.10). Check: `make verify`.

## 1. Direction / الاتجاه
Use the **dark sidebar desktop** as the reference. It is the only mockup with one icon style and no third-party marks. The light sunrise desktop becomes the light theme of the same system, not a second design.

اعتمد سطح المكتب الداكن ذو الشريط الجانبي كمرجع. الوضع الفاتح نسخة من نفس النظام وليس تصميماً ثانياً.

## 2. What the mockups get wrong / أخطاء النماذج
| # | Mockup | Problem | Fix |
|---|---|---|---|
| 1 | All | Memory widget says 3.4 / 4 MiB (85%) but the bar is filled about 58% (measured in pixels). | Bar width = used ÷ total, always. |
| 2 | Light, dark | "Mon, Dec 15". 2026-12-15 is a Tuesday (6 Rajab 1448 AH, Umm al-Qura). | Weekday is computed, never typed. |
| 3 | Taskbar variant | Four-pane start button, a branded browser icon, a store bag and a centred taskbar copy another vendor's OS. | Neutral glyphs (section 5). Drop this variant. |
| 4 | Light | Glossy 3D icons copy third-party office-suite and browser logos, mixed with flat icons. | One flat line-icon family. |
| 5 | All three | Three clock formats: "09:42 / Mon, Dec 15", "Mon, Dec 15 09:42", "9:50 AM / Dec 15, 2026". | One format, from locale settings. |
| 6 | Light | Brand orange used for small text fails WCAG AA on light (2.5:1). | Use `ember.800` for orange text on light. |
| 7 | Mark | Three different swoosh drawings (thick ribbon, thin blade, ribbon with dark underlayer). | Redraw one master mark as a vector (not done yet). |

The two uploads named `60277114-…png` are the same file (identical MD5).

## 3. Name / الاسم
`C11`: capital C, two digits, no space. In Arabic text keep it Latin inside an LTR isolate (FSI … PDI). Do not transliterate.

## 4. Mark / الشعار
- Mark: orange swoosh C. Lockup: mark + silver `11`.
- Never mirrored in RTL. Clear space = height of the C counter. Minimum: mark 16 px, lockup 32 px tall.
- Below 24 px: flat single colour, no gradient or shadow.
- On theme surfaces only, or on a photo with a 40% scrim.

## 5. Icons / الأيقونات
One family: 1.5 px stroke, rounded joins, 24 px grid, `currentColor`. Directional icons mirror in RTL; clocks, search, check and media-play do not.

| Mockup icon | Replace with |
|---|---|
| Four-pane start button | C11 mark (16 px flat) |
| Branded browser globe | Globe outline, label "Web / الويب" |
| Office-suite logo | Page with lines, label "Documents / المستندات" |
| Store bag | Box, label "Apps / التطبيقات" |
| Shield with check | Keep (generic) |

## 6. Colour / الألوان (measured WCAG 2.x ratios)
| Role | Dark | Light |
|---|---|---|
| Surface | `#07080B` | `#FFF6EE` |
| Raised card | `#16171C` | `#FBE6D4` |
| Text | `#F2F2F4` (17.9:1) | `#1A1716` (16.7:1) |
| Muted text on card | `#8E919A` (5.7:1) | `#5A524D` (6.3:1) |
| Orange text | `#FA7A0A` (7.5:1) | `#8F3A06` (7.1:1) |
| Meter fill on track | `#FA7A0A` on `#24262D` (5.7:1) | `#B34A08` on `#F2D3BA` (3.8:1) |
| Focus ring | `#FFA45C` (10.2:1) | `#B34A08` (5.0:1) |
| Text on orange fill (`onAccent`) | `#07080B` on `#FA7A0A` (7.5:1) | `#07080B` on `#FA7A0A` (7.5:1) |
| Control edge (`borderStrong`) | `#70747F` (4.3:1 surface, 3.8:1 card) | `#8A7565` (4.1:1 surface, 3.6:1 card) |
| Divider (`border`) | `#3A3D46` (1.9:1) | `#F2D3BA` (1.3:1) |

- Light text on an orange fill fails (`#F2F2F4` on `#FA7A0A` = 2.4:1). Anything on an orange button uses `onAccent`.
- `border` is decorative only. Where a line is the only sign of a control's edge (inputs, checkboxes, toggles), use `borderStrong`; WCAG 1.4.11 needs 3:1.
- Meter fill is measured against its track, where it actually sits: light `#B34A08` on `#F2D3BA` = 3.8:1.
- Silver `#C9CBD0` is 1.5:1 on the light surface. The `11` numeral is decoration; it must never be the only carrier of information.

Brand orange `#FA7A0A` and the charcoals were sampled from the mockup pixels. Every measured pair is listed in the token file and checked by `tools/contrast.py` (18/18 pass).

## 7. Type / الخط
- `Noto Sans Arabic` + `Noto Sans` in one stack; `Noto Sans Mono` for the terminal. OFL licence; the font files must be vendored in the repo, never fetched.
- Body 14 px, line height 1.6. Widget numbers 24 px bold, tabular figures.
- Rule: `letterSpacing` is 0 in every typography token that can carry Arabic. Any other value breaks the joins between Arabic letters. No italic for Arabic emphasis.

## 8. Memory widget / مؤشر الذاكرة
- Content: label, `used` (metric style), `/ total` (muted), bar.
- Bar: 6 px, radius 4 px, fill from inline-start, width = used ÷ total. Warning state at 85%.
- Accent stripe on the inline-start edge (left in English, right in Arabic).
- Unit `MiB`. Arabic UI: digits follow the user setting (0-9 or ٠-٩, decimal ٫); `MiB` stays Latin in an LTR isolate. Example: `٣٫٤ MiB / ٤ MiB`.

## 9. Language and locale / اللغة والإعدادات
Direction, digits, calendar (Gregorian, Umm al-Qura Hijri, or both) and 12/24 h clock are user settings. Full rules: the `bilingual-rtl-ui` skill.

## 10. Not done yet / لم يُنجز بعد
- Master vector of the mark (SVG) and the icon set.
- Font files not vendored; licence files not added.
- An Arabic text shaper and bidi implementation in the C11 renderer. Without them Arabic text will render as broken, unjoined letters. This is the largest engineering cost in this identity.
- Python tooling here only checks the tokens; nothing in it ships in the OS.

"YJSON" in the request was read as YAML/JSON-compatible token files. JSON is the source of truth; no new format was invented.

The schema and `tools/validate_tokens.py` accept all 13 DTCG types (including cubicBezier, strokeStyle, border, transition, shadow, gradient), all 14 colour spaces, the `none` component keyword, lowercase or uppercase hex, and JSON Pointer `$ref` as well as `{alias}` references. `tests/test_spec_cases.py` holds 12 valid shapes from the spec and 12 broken ones.
