# Reference specifications (redistributable copies)

Copies of the specifications Clio implements, committed for offline use. Only documents whose
licence permits redistribution are here, unmodified. The full list, including documents that
must be obtained separately, is in docs/SPECIFICATIONS.md; `tools/fetch_specifications.py`
re-downloads everything into the gitignored `specs/downloads/`.

| File | Document | Licence / terms |
|---|---|---|
| rfc1952.txt, rfc3164.txt, rfc3339.txt, rfc5424.txt, rfc5425.txt, rfc5426.txt, rfc6587.txt | IETF RFCs | IETF Trust Legal Provisions: RFCs may be reproduced in full, unmodified |
| w3c-trace-context.html | W3C Trace Context Recommendation | W3C Software and Document License (permissive, notice retained) |
| otlp-logs-proto.proto, otlp-metrics-proto.proto, otlp-trace-proto.proto | OpenTelemetry protocol | Apache License 2.0 (header retained) |
| perfetto-trace-packet.proto | Perfetto trace packet | Apache License 2.0 (header retained) |
| dwarf5.pdf | DWARF Debugging Information Format v5 | GNU Free Documentation License 1.3 (licence text included in the document) |
| arm-semihosting.rst | Arm Semihosting specification | CC-BY-SA-4.0 (Arm Limited) |

Not included, because their terms do not allow redistribution or state no licence: POSIX
pages (IEEE and The Open Group, all rights reserved), Common Trace Format 1.8.3 (no licence
stated), Arm architecture reference manuals and the CMSDK TRM (Arm portal terms), the COBS
paper (publisher copyright).

SHA-256 of each file as fetched on 2026-12-07:

```
164ef0897b4cbec63abf1b57f069f3599bd0fb7c72c2a4dee21bd7e03ec9af67  rfc1952.txt
cbb277a5ceb723d07a4791f3b4fd892424516c76945eb17a7431ac4d024977b2  rfc3164.txt
9ab2b8864a85dca73a88f49b0927bc7bc85f596926e4fd1890905777924e700a  rfc3339.txt
24d91f90a05d2536730ada929c296f45ae9cd72226e22b6775ad8c04cae37a53  rfc5424.txt
a807ec7024fb200e9cf91590cfe41ac06029fb48bf9ddba088862bc134647639  rfc5425.txt
e39b8df74e60d463d06fa9301f7347688184ad043e4ff026f9bf7697eae16bf5  rfc5426.txt
83281c1791d508d02d10f917db148a0dada21140d88319176146c4f6d2da4ff3  rfc6587.txt
9e7228d2a91c5aa4bef6e7f610366a2000274ee51699053e10c8ac3f0b8965be  w3c-trace-context.html
0c9d0c45eea723d38ef28ee13135ff61c037387f41cacc476ccac3485d6c138a  otlp-logs-proto.proto
9663b2670f980041e73a71a7c09fdf4fe0bc64056be762f2fcbd2642c4d112a3  otlp-metrics-proto.proto
41613c59a81c1742a9d2d7c7b8f6ddc7a4bae27438ef7a01ff464c240434dddf  otlp-trace-proto.proto
f3b2991e28e527bafb77341ebfbc399c67d1e801749c4923e405697a158103b6  perfetto-trace-packet.proto
cc9a9b49163aa7c65923b45ade0df6f5dff5ee50ecf8e5938c03ffbfa06a25e4  dwarf5.pdf
a9e8cb6f15b17caab7a1091d296e0108e8ee8919a58967b7618a9f837e2a47af  arm-semihosting.rst
```
