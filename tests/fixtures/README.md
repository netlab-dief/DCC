# HTT type 19 fixtures

`htt_cca_type19_{a,b,c,d}.txt` reproduce byte-for-byte the text layout of the
ath11k printers `htt_print_pdev_cca_stats_hist_tlv()` and
`htt_print_pdev_stats_cca_counters_tlv()`. That includes the field order, `0x%x`
bitmap, column header and `|%10u| %10u| %10u| %11u| %10u| %11u| %18u| %10u|`
row widths. Each file holds a 1000 ms block (10 records), a 100 ms block
(10 records) and a cumulative block (`collection_interval = 4294967295`).

The counter values are **synthetic**, not captured from hardware: reading debugfs
requires root. Successive snapshots slide the same 100 ms history:

| File | 100 ms history | Newest record | Relative to the previous snapshot |
| --- | --- | --- | --- |
| a | records 0–9 | rx_clear 25000 / cnt 100000 | — |
| b | records 1–10 | 40000 / 100020 | +1 window |
| c | records 3–12 | 10500 / 99950 | +2 windows (1 lost) |
| d | records 4–13 | 22000 / 100000 | +1 window |

To add a real capture, see [hardware verification](../../docs/cbr-htt.md#hardware-verification).

These fixtures validate text/counter handling, not RF accuracy or firmware-window
age. A valid newest record after a multi-window advance does not prove control
continuity; see [HTT timing limitations](../../docs/cbr-htt.md#control-timing-limitations).
