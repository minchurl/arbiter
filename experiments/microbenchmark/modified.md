# modified — 동기화를 수정했던 이전 실험

[코드: modified.cpp](modified.cpp) · [실측 원자료: modified.json](results/modified.json) · [이번 original 실험](original.md)

**ballast를 50% CXL에 두었을 때 +19.02%가 나온 것은 이 버전이다.**
이전에 측정했던 수정 코드를 `modified.cpp`로 옮겼다. 이번 정리에서 워커 동작은 바꾸지 않았다.

## original과 다른 점

| 항목 | 이번 `original.cpp` | 이전 `modified.cpp` |
|---|---|---|
| 읽기 | 원본의 volatile 접근과 버전 비교 | atomic load, 잠금/버전 변경 시 재시도 |
| 쓰기 | 원본 `__sync` CAS 경로 | 이미 잠긴 상태를 제외하고 CAS, atomic store로 공개 |
| entry 크기 | 32 bytes | 측정 빌드에서 64 bytes |
| epoch 갱신 | `fetch_add` | 측정 빌드에서 `store` |
| 할당 연결 | 외부 래퍼 `micro_new_site` → `arbiter_new_site` | 초기화 함수에서 `arbiter_new_site` 직접 호출 |
| ballast 설정 | 실행 스크립트가 환경변수 전달 | 실행 스크립트가 CLI 옵션 전달 |

`build.py`는 modified를 `ARBITER_MICRO_ENTRY_BYTES=64`, `ARBITER_MICRO_EPOCH_STORE=1`로 빌드한다.
따라서 두 버전의 처리량 차이 전체를 atomic load 하나의 영향으로 해석할 수 없다.

## 이전 실측 결과

2026-12-11 측정. 모든 행에서 **32 workers, ballast 8 GiB, read 50%, noise 없음**,
CPU/일반 메모리 node 0, CXL node 2, **table은 항상 CXL**이다.
entry 개수와 ballast의 CXL 비율을 아래처럼 바꿨다.

| Entries | 비교한 ballast CXL 비율 | 0% 평균 (Mops/s) | 변경 후 평균 (Mops/s) | 변화율 | 측정 횟수 |
|---:|---:|---:|---:|---:|---|
| 16 | 0% → 50% | 58.549 | 69.648 | **+19.02%** | 조건당 30초 × 5회 |
| 16 | 0% → 100% | 58.408 | 40.283 | −30.99% | 조건당 20초 × 3회 |
| 256 | 0% → 50% | 532.162 | 127.404 | −76.06% | 조건당 20초 × 3회 |

변화율은 **같은 라운드의 `(변경 후 / 0% − 1) × 100`을 계산한 뒤 평균**한 값이다.
각 행은 독립적으로 측정했으므로 0% 평균도 별개다. 16 entries·50% 조건은 5개 라운드 모두 증가했다.
총 22회 측정의 명령·로그·실제 페이지 배치를 원자료에 보존했다.

50% 배치는 `MPOL_INTERLEAVE`로 **4 KiB 페이지를 local/CXL에 교대로 배정**한다.
확률적으로 배열 전체를 한쪽에 배정하는 방식이 아니다. 0%는 ballast 전체 local, 100%는 전체 CXL이다.
이번 original의 10% 간격 실험에 사용한 2 MiB 구간 배치와 구별해야 한다.

관측 결과는 **작은 table(16 entries)과 ballast 50%라는 조합에서 개선됐다**는 것이다.
ballast를 모두 CXL로 보내거나 256 entries로 늘린 경우에는 오히려 느려졌다.
이 결과만으로 성능 변화의 하드웨어 원인을 확정할 수는 없다.

## 실행

저장소 루트에서 실행한다. 공용 의존성과 파일 구성은 [original 문서](original.md#실행)를 참고한다.

```sh
python3 experiments/microbenchmark/build.py
python3 experiments/microbenchmark/run.py modified
```

현재 기본값은 **0% / 50% 각각 30초·1회**, 자동 재시도 없음이다.
표의 과거 결과는 당시의 반복 측정 결과이며, 이번 정리 과정에서 새로 측정하지 않았다.
entry 개수와 비교 비율은 다음처럼 바꾼다.

```sh
python3 experiments/microbenchmark/run.py modified --entries 256 --percent 0 50 --duration 20
python3 experiments/microbenchmark/run.py modified --entries 16 --percent 0 100 --duration 20
```

과거와 같은 반복 횟수가 필요할 때만 명시적으로 `--rounds 5` 또는 `--rounds 3`을 추가한다.
이 버전의 배치는 과거와 같은 0/50/100%를 지원한다. `--dry-run`은 설정만 출력한다.
새 실행은 `build/runs/`에 JSON 한 개를 남긴다.
기존 실측 원자료는 `results/modified.json`의 `confirmation`, `boundaries`에 나눠 담았다.
각 원자료의 빌드 해시와 경로는 **당시 측정본**의 기록이며, 파일명 정리 후 새 빌드와는 구분된다.
