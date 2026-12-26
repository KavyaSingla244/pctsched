## Equal-time comparison on real-application bugs

Each cell: failures / runs within the same time budget (2 min; pbzip2 5 min; bzip2smp 30 s), then the time of the first failure. Bold = found.

| program | Linux default | Linux + stress-ng | rr --chaos | pctsched d=2 | pctsched d=3 | pctsched d=3, 2 CPUs |
|---|---|---|---|---|---|---|
| aget | **545/11719 (4.7%)**, first at 0.3 s | **2/8137 (0.025%)**, first at 37.3 s | 0/683 (0.0%) | 0/13694 (0.0%) | **1/14137 (0.0071%)**, first at 14.0 s | **140/13602 (1.0%)**, first at 1.6 s |
| stringbuffer | **123/16167 (0.76%)**, first at 2.2 s | **136/12168 (1.1%)**, first at 0.7 s | **134/508 (26.4%)**, first at 0.3 s | **7957/16135 (49.3%)**, first at 0.0 s | **7914/15522 (51.0%)**, first at 0.0 s | **1981/15923 (12.4%)**, first at 0.1 s |
| safestack | 0/16882 (0.0%) | 0/10544 (0.0%) | 0/482 (0.0%) | 0/14690 (0.0%) | 0/15097 (0.0%) | 0/15705 (0.0%) |
| qsort_mt | **2/19318 (0.01%)**, first at 31.2 s | **32/10442 (0.31%)**, first at 1.3 s | 0/683 (0.0%) | **1/18020 (0.0055%)**, first at 73.7 s | **1/17400 (0.0057%)**, first at 58.8 s | **8/17165 (0.047%)**, first at 11.9 s |
| pbzip2 | 0/302 (0.0%) | 0/1902 (0.0%) | 0/397 (0.0%) | **23/467 (4.9%)**, first at 5.9 s | **28/528 (5.3%)**, first at 4.6 s | 0/285 (0.0%) |
| bzip2smp | 0/1182 (0.0%) ✓ | 0/401 (0.0%) ✓ | 0/91 (0.0%) ✓ | 0/647 (0.0%) ✓ | 0/652 (0.0%) ✓ | 0/753 (0.0%) ✓ |
| **bugs found (of 5)** | **3** | **3** | **1** | **3** | **4** | **3** |

## Runs per second (throughput within the budget)

| program | Linux default | Linux + stress-ng | rr --chaos | pctsched d=2 | pctsched d=3 | pctsched d=3, 2 CPUs |
|---|---|---|---|---|---|---|
| aget | 97.6 | 67.8 | 5.7 | 113.4 | 117.6 | 113.3 |
| stringbuffer | 134.7 | 101.4 | 4.2 | 134.3 | 129.1 | 132.7 |
| safestack | 140.7 | 87.9 | 4.0 | 122.4 | 125.6 | 130.5 |
| qsort_mt | 161.0 | 87.0 | 5.7 | 149.3 | 144.8 | 142.9 |
| pbzip2 | 1.0 | 6.3 | 1.3 | 1.5 | 1.7 | 0.9 |
| bzip2smp | 39.4 | 13.4 | 3.0 | 21.5 | 21.6 | 25.0 |
