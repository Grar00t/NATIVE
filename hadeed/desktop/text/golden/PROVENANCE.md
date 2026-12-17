# Golden text images

Produced on 2026-11-30 by `make -C hadeed -f desktop/Makefile text-images` with
FreeType 2.14.2, GCC 15.2.0 and the Unicode 16.0.0 tables of the host Python.
Each image was compared by eye with the same string rendered by Pillow 12.1.1 with RAQM
layout (HarfBuzz shaping, FriBiDi ordering) using the same font files. Arabic letter
forms and order agreed. Expected differences: the reference draws harakat, and draws a
box where its single font has no Latin or digit glyph. The review was made by the
assistant that wrote the code; no person has reviewed these images yet.

`mixed-reserved-isolated.png` was added on 2026-12-16. Its visual code point order is asserted
by the test and the assistant looked at the image; it was not compared with the Pillow rendering.

A different FreeType version may rasterize differently and fail the byte comparison.

## Font files

| File | SHA-256 |
|---|---|
| NotoSans-Bold.ttf | `1df075a380fc7cb898acf64c1f7b3b4dd780de3caa860178bf929de35817a913` |
| NotoSans-Regular.ttf | `478c558ea716033cd60c03438f628dfa75694dcf6b5f6d505a2f05fd2b4f3823` |
| NotoSansArabic-Bold.ttf | `4e5462d2e8be880317b9f49b5b2da109ddb6a3563d91cc604b67f3535832a555` |
| NotoSansArabic-Regular.ttf | `bdff3e5659d67e67def05b33f749683b9376ae819d65d3dd62ac4640b3aaef48` |
| NotoSansHebrew-Regular.ttf | `cdefaf8efd47045f6820928eba84db5bed7557539328952b5f828315485e02ee` |

## Images

| Image | SHA-256 |
|---|---|
| arabic-bayt.png | `3f971ab87ce788c321afa30b218983dc132207544312425ef3542809c61e787b` |
| arabic-clock.png | `4d71b1907224cebd40f329445096f4d44d1f8b50add694c1d13050ac609e661b` |
| arabic-digits.png | `42d6c13ec1c1281715b78b9d79ad6c582cbad366abf2ad8bb40b0a3afcc4d28b` |
| arabic-hadeed.png | `21ca79b870197b8fc16c00c9e841804342c83dd4238107b4e1f2d01c6a6a9bef` |
| arabic-la.png | `976b09098e216992bbeea3e164957f0a6f586d23c744d7e25c5fdc3508dcdde6` |
| arabic-lam-alef-hamza.png | `d18a7e1b9cac269ae9ee0f2380baa080462eaa428f136e613de5d3409eb33644` |
| arabic-lrm-inside.png | `8803060e45f562cdb0acbaf2cabf92f408fa4b7fc9cb62452d3be89dae64de13` |
| arabic-marks.png | `cd7946c057ab4b7b24e3f04879794c3a7a522807419343e86636436d43434d82` |
| arabic-salam.png | `486262009c0aea2cb59ea86b036da58928d3e14b9463088ff32613b74bfe03b6` |
| arabic-sentence.png | `996d9433bc7f0548a38262d425ba8316dabe729b6776729948c8c52eabcb8377` |
| arabic-title.png | `201fd5f00fbee7367f98bc12ea5a6ff722e88a2c210fe8620bc166d6313a2e72` |
| arabic-zwnj.png | `d2b3d397b334c62952564074c5b0aab78d75f9711cdf8ea8c0f11ad81bbd6a57` |
| cyrillic.png | `4d08793cf52a0544328ef006757f9f6a4f8488a6ec962c9a741774b1a55bcdba` |
| greek.png | `1941a05fbe0eae3a15c456d1350ef377374551da538a4a5c214c30b01be29a37` |
| hebrew.png | `6fa3f8861df9a4af0757345739bdf75e19c46241a6090f925b28842770c6a7bc` |
| latin-with-arabic.png | `ce19d97dc9bd3abc22f0a88390bdc0d6a814402eecbf3b1c13e516280970175a` |
| latin.png | `88eb8a402513a1e435e4dfc33217bbd20ee0b1d6831460e2a6a4c0274f219e39` |
| mixed-parentheses.png | `edc371da8a52f76df3945ac992329772bc1a927f28f72973d3261206844a6740` |
| mixed-reserved-isolated.png | `5205177edd2d93ac152887ea214135574844afebf69ad63427e7467da1c8a495` |
| mixed-reserved.png | `7c8a23fe24f88fcd1c012e91cfbef7f9af6ef801ce680f6c686d6be01ff66a1e` |
| persian.png | `01546ce0cb150aac7deed3402e4ede5ed3b1b63116ca7545804ef43c07776755` |
