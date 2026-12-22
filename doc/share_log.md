# Share Log

DATUM Gateway can write a record of every share it accepts, for statistics, monitoring, or other programs to use. It is off by default.

To enable it, set a directory in the `logger` section of the configuration file:

```json
"logger": {
	"share_log_dir": "/var/log/datum_shares",
	"share_log_keep_days": 7
}
```

The directory is created if needed, but its parent must already exist. With `share_log_keep_days` set to 0, old files are never deleted.

## Files

There is one file per day (UTC), named `shares-YYYY-MM-DD.jsonl`. Each line is one JSON object:

```json
{"v":1,"ts":1766361600123,"worker":"bc1qexample.rig1","diff":600000000000000.0,"target":281474976710656.0,"height":928114,"block":false}
```

| Field | Meaning |
|---|---|
| `v` | Format version. Fields may be added without changing it. |
| `ts` | When the share was received, in milliseconds since the Unix epoch. |
| `worker` | The username the miner sent with the share, before any [username modifiers](usernames.md). Cut to 191 bytes. |
| `diff` | The difficulty the share actually reached (2^256 / hash). |
| `target` | The difficulty the miner was asked for. |
| `height` | The height of the block being worked on. |
| `block` | Whether the share met the network target. `null` means the gateway cannot tell, because the pool uses anti-withholding. |

Difficulties are in expected hashes, the same scale as the dashboard. To estimate a hashrate, add up `target` over a period and divide by its length in seconds.

"Accepted" means accepted by this gateway. The pool may still reject a share later.

## Reading the files

- Records are written about once a second. A line without a newline at its end may still be being written.
- Skip lines that are not valid JSON. One can be left behind by a crash or a full disk.
- A few records may be added to a day's file shortly after midnight, and records may be slightly out of order.
- If the disk cannot keep up or is full, records are dropped rather than delaying miners. The gateway's log says how many.

The files contain miners' usernames, which usually include their Bitcoin addresses.
