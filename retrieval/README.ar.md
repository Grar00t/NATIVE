# retrieval | الاسترجاع

العربية | [English](README.md)

بحث نصي محلي لمشروع NATIVE. يبني فهرس `.dalw` من مستنداتك، ويجاوب على الاستعلامات مع تجذيع عربي، ويعطيك مع كل نتيجة **إيصال**: أي شارد، وأي مستند، وأين النص في المصدر الأصلي. ما يطلع شيء من جهازك.

## الهيكل

| المجلد | وش فيه |
|---|---|
| `lowlevel/` | مكتبة فهرس DALW (`dalw.c` وSHA-256 وتقاطع قوائم الإدراج وSimHash) وأداة `dalw-cli`. |
| `native/` | مكتبة C صغيرة: طابور الكراولر، المستند، البحث، الرسم، التخزين، القياس. |
| `search/` | مشروع CMake: كراولر يحترم robots.txt (RFC 9309)، تحليل الروابط، حارس عناوين الجلب (`net_guard.hpp`)، استخراج HTML، الفهرس. |
| `tools/` و`ui/` | أدوات مساعدة وعميل سطح المكتب. |
| `index-docs.sh` | سكربت يفهرس مجلد مستندات. |

> في `native/` و`search/` ملفان بنفس الاسم `niyah_crawler.h` وبنفس أسماء الدوال لكن بواجهتين مختلفتين. نسخة `search/` هي الأكمل (robots.txt وسقف ذاكرة ثابت). لكل ملف حارس تضمين خاص به، والمترجم يوقف بـ `#error` إذا اجتمعا في وحدة ترجمة واحدة. خلّ واحد بس.

## بداية سريعة

ابنِ من جذر المستودع (لينكس أو WSL مع الأدوات المذكورة في README الجذر):

```sh
make retrieval
```

سوّ فهرس لمستند واحد. المدخل ملف TSV من سبعة حقول تفصلها Tab:

`url  title  warc_file  warc_offset  warc_len  sha256_of_source_range  text`

```sh
printf 'The capital of Saudi Arabia is Riyadh.\n' > src.txt
LEN=$(wc -c < src.txt)
SHA=$(sha256sum src.txt | cut -d' ' -f1)
printf 'https://example.test/a\tCapital\tsrc.txt\t0\t%s\t%s\tThe capital of Saudi Arabia is Riyadh.\n' "$LEN" "$SHA" > docs.tsv

retrieval/lowlevel/dalw-cli index demo.dalw docs.tsv
retrieval/lowlevel/dalw-cli search demo.dalw 5 capital riyadh
```

`search` يطبع إيصالًا لكل نتيجة على stdout، وسطر ملخص (`# N hits, M shard(s), T ms`) على stderr.

## الأوامر

```
dalw-cli index OUT.dalw IN.tsv [--skip-invalid]
dalw-cli search|search-any A.dalw[,B.dalw] K words...
dalw-cli info SHARD
dalw-cli verify SHARD [EXPECTED_BODY_SHA256]
dalw-cli batch-match SHARD [--rows] < queries.txt
dalw-cli fingerprints SHARD
dalw-cli duplicates SHARD [0..3]
dalw-cli cite SHARD DOC SOURCE QUOTE
```

- `index` يوقف عند أول سطر خربان. مع `--skip-invalid` يتجاوز الأسطر الخربانة ويقول لك كم تجاوز.
- `search` يشترط وجود كل الكلمات، و`search-any` يكفيه واحدة. `K` لازم يكون عددًا صحيحًا موجبًا. عدة شاردات تنكتب مفصولة بفواصل.
- `info` يطبع عدد المستندات والمصطلحات والرموز، والحجم، وعلم `verified`، وبصمة SHA-256 للجسم.
- `verify` يعيد فحص ذيل SHA-256. مرّر بصمة متوقعة إذا تبغى تثبّت الشارد على نسخة معروفة.
- `batch-match` يقرأ استعلامًا في كل سطر من stdin، ويطبع أرقام المستندات المطابقة كمصفوفة JSON لكل سطر.
- `fingerprints` يطبع SimHash لكل مستند. `duplicates` يعرض أزواج المستندات المتشابهة ضمن مسافة هامينغ (الافتراضي 3 وهو الحد الأقصى).
- `cite` يتأكد أن اقتباسك موجود فعلًا داخل مدى المصدر، وأن المدى ما زال يطابق SHA-256 المسجّل، ثم يطبع الإزاحة والطول بصيغة JSON.

## متغيرات البيئة

| المتغير | أثره |
|---|---|
| `DALW_EXACT` | أي قيمة غير `0` تعني مطابقة حرفية. بدونه أو `0` يشتغل التجذيع العربي. |
| `DALW_VERIFY` | إذا انضبط، `search` يتحقق من SHA-256 للشارد قبل ما يجاوب. |
| `DALW_ISECT` | يفرض مسار التقاطع: `scalar` أو `avx2` أو `avx512`. |

## الإيصالات والسلامة

كل شارد ينتهي بذيل SHA-256 طوله 32 بايت. البصمة تغطي الجسم فقط، فآخر 32 بايت ما تدخل في الحساب. الإيصال يربط النتيجة بشاردها ومستندها وموقعها في المصدر الأصلي. و`cite` يزيد خطوة: يعيد قراءة بايتات المصدر بنفسه.

## الاختبارات

```sh
make -C retrieval/lowlevel test test-adapter test-json
make -C retrieval/native test
cmake -S retrieval/search -B build/search && cmake --build build/search
ctest --test-dir build/search --output-on-failure
```

و`make check-components` من الجذر يشغّلها كلها.

## مشاكل معروفة

- `dalw-cli info` يفتح الشارد دائمًا بدون تحقق، فيطبع `verified=0` حتى مع `DALW_VERIFY=1`. أما `verify` فيقولها صح.
- `cite` يفتح `SOURCE` نسبةً لمجلدك الحالي، فشغّله من المجلد اللي فيه ملف المصدر أو استخدم مسارًا مطلقًا.

## ملاحظة

كتبت هذا الملف من الكود وملفات Makefile. أوامر البداية السريعة ما انجرّبت بعد على نسخة نظيفة.
