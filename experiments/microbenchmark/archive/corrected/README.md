# Microbenchmark 설정과 재현

이 디렉터리는 **table 크기와 ballast의 DRAM/CXL 배치가 처리량에 주는 영향**을 확인하기 위한 독립 실험이다. 원본 코드, 동기화를 수정한 기준 코드, 배치 옵션을 추가한 코드, 빌드·실행 script, 결과를 함께 보관한다. 실행 결과는 [RESULTS.md](RESULTS.md)에 정리한다.

2026-12-11 실제 재현에서는 **16 entries + ballast CXL 50%가 +19.02%**였다(30초 × 5쌍). 16 entries + CXL 100%는 −30.99%, 256 entries + CXL 50%는 −76.06%였다(각 20초 × 3쌍). 모두 table을 CXL에 고정하고, 같은 entry 개수에서 ballast 전부 DRAM인 경우와 비교했다. 자세한 설정과 원자료는 결과 문서에 있다.

## 어떤 설정을 바꾸면 되는가

| 바꿀 항목 | 설정 / 실행 인자 | 다시 빌드? |
|---|---|---|
| Entry 개수 | JSON `table_size` / `--table-size 16` | 필요 없음 |
| Ballast CXL 비율 | JSON `ballast_percent` / `--ballast-cxl-percent 50` | 필요 없음 |
| Worker 수 | JSON `victims` / `--victims 32` | 필요 없음 |
| 읽기 비율 | JSON `read_percent` / `--read-pct 50` | 필요 없음 |
| Ballast 크기 | JSON `ballast_mib` / `--ballast-mb 8192` | 필요 없음 |
| Table을 둘 node | JSON `table_node` / `--table-node 2` | 필요 없음 |
| Entry 크기 | `build.py --entry-bytes 32` 또는 `64` | 필요 |
| Epoch 구현 | `build.py --epoch-store 0` 또는 `1` | 필요 |

**원본에는 ballast 배치 기능이 없다. 이번 수정본에 한 번 추가했으므로 이후에는 설정만 바꾸면 된다.** 50%는 페이지를 node 0과 node 2에 번갈아 배치하는 `MPOL_INTERLEAVE`다. 작업마다 동전을 던져 할당하거나 새로 옮기는 구현이 아니다. Ballast는 시작할 때 한 번 할당하고 초기화하며, worker는 무작위 인덱스로 읽기만 한다. 따라서 접근도 대략 절반씩 두 node에 걸린다.

원래 +15.62%를 관측했던 조건은 **16 entries, 64 B/entry, 32 workers, 읽기 50%, ballast 8 GiB, epoch store, noise 없음, table은 CXL**이다. 이 조건을 고정하고 ballast **0%와 50%**를 비교한다. “Entry 수를 줄인 것 자체가 15.62% 향상”이라는 뜻은 아니다.

## 파일 구성

```text
original/coherence_noise.cpp   제공된 337줄 원문 그대로
baseline/coherence_noise.cpp   당시 correctness 수정본 그대로
modified/coherence_noise.cpp   기준 코드 + 명시적 allocation/배치 CLI
support/placement.cpp          node/비율 설정, 실제 페이지 위치 검사
support/runtime/               a0d2210의 jemalloc 배치 runtime 원문
support/page-sample.h          기존 세 주소 샘플 검사
support/perf-window.h          기존 측정 구간 제어 helper
configs/confirm.json           16 entries, 0%/50%, 30초 × 5쌍
configs/boundaries.json        16 entries 전체 CXL, 256 entries 절반 CXL
configs/smoke.json             작은 입력의 correctness/배치 진단
build.py                      이 디렉터리의 소스로 빌드
run.py                        반복 실행·검증·원자료·요약 저장
check_checksum.py             단일 worker checksum 정답 대조, 기존 로그 재검사
diagnostics/serial_reference.cpp  별도 순차 정답 계산 프로그램
provenance.json                가져온 원문 파일의 출처와 SHA-256
build/                        생성한 실행 파일·diff·assembly·build manifest
results/                      실행 명령·로그·page 수·CSV·환경 manifest
```

`original`에는 writer lock, 비원자 공유 접근, 100%-read threshold 등의 문제가 있어 성능 기준으로 실행하지 않는다. 비교를 위해 내용을 보존했다. `baseline`에는 그 수정과 32/64 B layout·epoch 옵션이 있다. 기본 build는 **64 B + epoch store**다.

`modified`의 **`victim_thread()`는 `baseline`과 동일**하다. 변경한 부분은 초기화 시 allocation, 해제, CLI, 측정 밖의 배치 검사다. Build script가 worker 소스의 동일성을 확인하고 주소를 정규화한 assembly 비교도 저장한다.

당시 compiler가 삽입하던 `arbiter_new_site(..., site=4/5)` 호출을 C++에 명시적으로 넣었다. 따라서 이 실험은 **정해진 두 객체의 배치 효과**를 확인한다. 자동 companion 발견을 검증하는 실험은 아니다. LLVM pass와 전체 Arbiter build 없이 실행할 수 있다. Allocation 방식이 성능에 영향을 줄 수 있으므로 jemalloc extent 배치를 구현한 당시 runtime을 별도로 동봉했다. 이는 현재 프로젝트 runtime과 독립된 고정 사본이다.

## 빌드와 실행

필요한 환경: Linux, C++17 compiler(Clang 18 권장), Python 3.9+, `libnuma-dev`, `libjemalloc-dev`, `numactl`, GNU time, `objdump`, systemd user scope. 실제 DRAM/CXL node와 해당 메모리에 접근 가능한 권한이 필요하다. 여기서는 CPU/DRAM/CXL이 0/0/2다. 저장소의 `.tools` LLVM 18이 있으면 사용하고, 없으면 시스템 compiler를 찾는다. `--cxx /path/to/clang++`로 지정할 수 있다.

저장소 root에서:

```sh
python3 experiments/microbenchmark/build.py

# 먼저 작은 입력으로 동작·전후 페이지 위치를 검증한다.
python3 experiments/microbenchmark/run.py \
  --config experiments/microbenchmark/configs/smoke.json --diagnostic

# 주 결과: 같은 binary에서 ballast 0% 대 50%, 30초 × 5쌍.
python3 experiments/microbenchmark/run.py \
  --config experiments/microbenchmark/configs/confirm.json

# 성능이 나빠지는 경계 조건도 따로 확인한다.
python3 experiments/microbenchmark/run.py \
  --config experiments/microbenchmark/configs/boundaries.json
```

기본 출력은 이 디렉터리의 `results/YYYYMMDD-HHMMSS/`이며 시각은 Asia/Seoul 기준이다. `--output 새/디렉터리`로 지정할 수 있다. 기존 디렉터리는 덮어쓰지 않는다. 확인 실험은 초기화 등을 포함해 대략 7분, 경계 조건 실험은 대략 6분이 걸리며 host 상태에 따라 달라진다.

한 번만 직접 실행해 옵션을 살펴보려면:

```sh
numactl --cpunodebind=0 --membind=0 \
  experiments/microbenchmark/build/microbenchmark \
  --victims 32 --noise 0 --mode none --duration 30 \
  --table-size 16 --ballast-mb 8192 --read-pct 50 \
  --local-node 0 --cxl-node 2 --table-node 2 \
  --ballast-cxl-percent 50 --check-pages-after
```

반복 비교에는 자원 제한과 로그 검증을 적용하는 `run.py`를 사용한다. 직접 실행할 때도 반복문은 같지만, 위 간단 명령에는 runner의 메모리 제한·외부 CPU 부하 검사가 없다.

## 설정 예시

`configs/confirm.json`의 다음 부분을 수정하거나 파일을 복사해 새 설정을 만든다.

```json
{
  "name": "h16",
  "table_size": 16,
  "seconds": 30,
  "rounds": 5,
  "ballast_percent": [0, 50]
}
```

- `table_size: 256`이면 원소 256개다. 원소 하나의 크기는 바뀌지 않는다.
- `ballast_percent: [0, 50, 100]`이면 전부 DRAM, 절반 CXL, 전부 CXL을 비교한다.
- `read_percent: 50`은 workload의 읽기 확률이다. `ballast_percent: 50`은 메모리 배치 비율이다. 두 50의 의미는 다르다.
- `table_node: 0`이면 table을 DRAM에 둔 상태에서 ballast 배치를 비교한다.
- `rounds`는 1–6을 지원한다. 모든 bootstrap 조합을 열거하기 위해 상한을 두었다.

전체 config에는 위 `cases` 외에 CPU/node, worker, ballast 크기, 읽기 비율, 외부 CPU 부하 기준을 함께 기록한다. CLI `--ballast-cxl-cap-mib`는 추가적인 backing budget 진단용이다. 주 비교 JSON은 이 상한을 사용하지 않는다. Budget은 payload/RSS와 같지 않다.

## 무엇을 측정·검증하는가

1. 같은 실행 파일 hash로 모든 배치 조건을 실행한다. 홀수 round는 정순, 짝수 round는 역순이다.
2. Table·ballast 초기화와 thread 생성을 마친 뒤 30초 구간의 완료 작업 수를 센다.
3. 종료 후 reads+writes=ops, version 합=성공한 writes, lock 해제, epoch=ops를 검사한다.
4. **매 성능 실행에서 타이머 종료 후 객체의 모든 페이지를 조회**한다. `move_pages(..., nodes=nullptr)`는 위치 조회이며 migration을 하지 않는다.
5. Table이 지정 node에 있는지, ballast가 실제로 0%/50%/100%인지 검사한다. 50%는 경계 페이지 때문에 한 페이지 이내의 차이를 허용한다.
6. `--diagnostic`은 초기화 직후에도 모든 페이지를 검사해 전후 node 순서 hash를 비교한다. 이 실행의 처리량은 요약 표에 넣지 않는다.
7. 64 GiB/no-swap 제한과 외부 CPU 부하 검사를 적용한다. 오염된 시도는 로그를 보존하고 최대 세 번 시도한다. 머신 전체 독점 실행을 보장하는 것은 아니다.

처리량은 `operations / elapsed_seconds / 1e6`이다. 향상률은 **같은 round의 `(50% 처리량 / 0% 처리량 - 1) × 100`을 평균**한다. 초기화·페이지 검사·해제는 이 측정 구간에서 제외한다. `wall_seconds`는 그것들과 controller polling을 포함하므로 별도 지표다.

8 GiB 배열은 시작 주소에 따라 2,097,153개의 4 KiB 페이지와 겹칠 수 있다. 50%에서는 약 1,048,576개의 CXL 페이지가 관측된다. allocator 로그의 `target_assigned_bytes`는 여유 extent 등을 포함한 backing budget 계산값이므로, 이를 CXL payload 크기로 해석하지 않는다.

## Checksum 정답 대조

```sh
python3 experiments/microbenchmark/check_checksum.py
```

기존 성능 실행 파일을 그대로 사용해 단일 worker의 checksum과 별도 순차 reference가 계산한 정답을 비교한다. 16/256 entries, 읽기 0/50/100%, ballast CXL 0/50/100%, 최대 8 GiB payload를 포함한 15개 진단이다. 완료한 작업 수를 기준으로 재생하며 checksum과 쓰기 횟수가 다르면 실패한다. 이 진단은 성능 요약에 포함하지 않는다.

기존 다중 worker의 `checksum`은 실행 순서에 따라 달라지는 값이며, 기존 `status=ok`는 checksum 정답 대조가 아닌 version·lock·epoch 검사 결과다. 검증 범위와 실제 대조 결과는 [결과 문서](RESULTS.md#checksum은-정답과-일치하는가)에 설명한다.

## 변경 내용 보기

```sh
diff -u experiments/microbenchmark/original/coherence_noise.cpp \
        experiments/microbenchmark/modified/coherence_noise.cpp

# 배치 관련 변경만 보려면 correctness 수정본과 비교한다.
diff -u experiments/microbenchmark/baseline/coherence_noise.cpp \
        experiments/microbenchmark/modified/coherence_noise.cpp
```

빌드 때 같은 diff를 `build/original-to-modified.diff`, `build/baseline-to-modified.diff`에 생성한다. 원본 파일과 당시 runtime의 SHA-256은 `provenance.json`으로 고정했다.

이 디렉터리 전체를 복사하면 원문과 수정본, runtime, scripts가 함께 이동한다. 실행은 예전 `~/microbench`, ignored build, Git의 과거 branch를 읽지 않는다. compiler와 라이브러리는 설치된 시스템 것을 사용한다.
