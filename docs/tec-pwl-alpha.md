# TEC_PWL의 마이그레이션 임계값 조절

[ssdconfig.xml](../ssdconfig.xml)의 `Device_Parameter_Set`에서 `SWANS_PWL_Alpha` 값을 바꾼 뒤 시뮬레이터를 다시 실행한다. 재빌드는 필요 없다.

```xml
<SWANS_State_Evaluation>TEC_PWL</SWANS_State_Evaluation>
<SWANS_TEC_Scope>FULL_POLICY</SWANS_TEC_Scope>
<SWANS_PWL_Alpha>0.5</SWANS_PWL_Alpha>
<SWANS_Migration_Mode>EAGER</SWANS_Migration_Mode>
```

## TEC 기준 블록 선택

장치 XML의 `Device_Parameter_Set`에서 `TEC_Reference_Mode`를 선택한다. 각 SSD에서 퇴역한 블록까지 포함해 소거 횟수가 많은 순서로 순위를 매긴다.

| 모드 | 기준 순위 | 3,648블록, 초기 OP 20%, EoL 5% |
|---|---|---|
| `INITIAL_OP` (생략 시 기본값) | 초기 OP 블록 수 | 729번째 |
| `EOL_ADJUSTED` | 초기 OP 블록 수에서 EoL에 남는 OP 블록 수를 뺀 값 | 729 − 182 = 547번째 |

Park 실험에서 EoL에 맞춘 기준을 사용하려면 다음 값을 지정한다.

```xml
<TEC_Reference_Mode>EOL_ADJUSTED</TEC_Reference_Mode>
<SWANS_PWL_Alpha>0.25</SWANS_PWL_Alpha>
```

`EOL_ADJUSTED`는 `OP_RATIO`와 `OP_RATIO_OR_GC_NO_SPACE`에서 사용할 수 있다. OP 기준에 도달하면 최초 종료 SSD의 TEC 마모율이 100%가 된다. `GC_NO_SPACE`로 먼저 종료되면 100% 미만일 수 있다. GC와 수명 종료 조건은 그대로 유지한다.

결과 XML의 `TEC_Reference_Rank`는 내림차순 순위(1부터), `TEC_Reference_Index`는 오름차순 인덱스(0부터)다. 위 예에서 인덱스는 각각 2,919와 3,101이다. `TEC_User_Block_Boundary`는 두 모드 모두 2,919로 유지된다.

## 판정식

기본 TEC는 Ilhoon Shin의 *Tail Erase Count: A Wear Metric for Lifetime-Aware Management in Heterogeneous SSD Clusters*, §III-B 식 (6)·(7)을 따른다. [TEC 계산 코드](../src/ssd/TEC_Wear.h)는 선택한 기준 블록의 소거 횟수를 해당 SSD의 P/E 한도로 나눈다. 정책에서는 이 비율을 0에서 1 사이로 표현한다.

평균 마모율을 m, 가장 많이 마모된 SSD의 마모율을 h라고 두면 [동적 임계값](../src/policy/wear_metric.h)은 **T = m + α × (1 − m)** 이다. 이 식은 [PWL 논문 §III-A](https://past.date-conference.com/proceedings-archive/2015/pdf/0702.pdf#page=3)의 블록 임계값을 SSD별 TEC에 적용한 것이다. α는 평균부터 수명 한도까지 남은 구간에서 허용하는 비율이다.

| α | 평균 마모율 20%일 때 T | 평균 마모율 60%일 때 T |
|---:|---:|---:|
| 0.25 | 40% | 70% |
| 0.50 | 60% | 80% |
| 0.75 | 80% | 90% |

- **h > T**일 때 이동을 검토한다. 같으면 이동하지 않는다. 새 호스트 쓰기와 이동 가능한 존 및 목적지도 필요하다.
- α의 범위는 0~1이다. 생략하면 0.5로 계산해 기존 중간값 식을 유지한다. 0이면 평균을 초과할 때, 1이면 유효 범위에서 임계값을 넘을 수 없어 새 PWL 이동이 시작되지 않는다. 리디렉션은 별도다. RAID0 대조군에는 `SWANS_Enabled=false`, `op_zone_migration=false`, `EAGER`를 쓴다.
- 이전 실험의 `SWANS_PWL_Initial_Threshold_Percent`도 0~100으로 입력할 수 있다. 예를 들어 25는 α 0.25와 같다. 같은 XML 파일에서 두 이름을 함께 쓰거나 같은 이름을 반복하면 오류가 발생한다.
- `SWANS_TEC_TH_Critical_PctPoint`는 TEC 표준편차 방식의 기준이다. PWL 실험에서는 기존 설정을 유지하고 α만 바꾼다. `FULL_POLICY`에서는 TEC의 두 임계값이 0 ≤ Precautionary < Critical을 만족해야 한다. `MIGRATION_ONLY`에서는 이동 판정에만 TEC를 사용하고 배치에는 쓰기량을 쓴다.

## 팀 공통 실험

[공통 SSD 설정](../ssdconfig.xml)은 SSD 4개, 초기 OP 10%, 이상적 매핑, 첫 쓰기 전 읽기 직접 초기화, OP 존 이동을 사용한다. 정책 평가 주기는 일반 40초, 배치 80초, 이동 120초다. 이동이 완료될 때마다 모든 존의 인기도가 절반으로 줄어든다.

- **종료 조건**은 `OP_RATIO_OR_GC_NO_SPACE`다. SSD 하나에서라도 아래 두 조건 중 하나가 먼저 성립하면 바로 종료한다. 결과 XML의 `EOL_Reason`으로 원인을 구분한다.
  - `OP_RATIO`는 (초기 OP 블록 수 − 수명이 다해 퇴역한 블록 수)를 전체 물리 블록 수로 나눈 값이 5% 이하일 때 기록한다. 초기 OP는 10%다.
  - `GC_NO_SPACE`는 쓰기 공간이 부족하고 진행 중인 작업이나 GC로도 필요한 공간을 확보할 수 없을 때 기록한다. GC 후보가 일시적으로 없는 것만으로는 종료하지 않는다.
  - 두 원인을 별도로 집계하고 종료 시점까지 완료된 호스트 쓰기량을 비교한다. 예전 실행 파일은 결합 모드를 지원하지 않으므로 같은 커밋에서 다시 빌드한다.
- **TEC 적용 범위**는 `FULL_POLICY`가 기본이다. 두 범위 모두 기존 데이터의 이동 여부를 TEC와 PWL로 결정한다. 차이는 빈 존에 처음 쓰는 요청의 배치다. `FULL_POLICY`는 SSD별 TEC 마모율의 표준편차가 5%p 이상이면 리디렉션을 검토한다. `MIGRATION_ONLY`는 대신 SSD별 누적 논리 쓰기량의 표준편차가 8 MiB 이상인지 확인한다. 이때 쓰기량에는 호스트 쓰기와 완료된 이동 쓰기가 포함된다. 두 기준 모두 현재 XML 값이며, 실제 리디렉션에는 출발·목적지의 빈 존 등 추가 조건이 있다.
- **개인 트레이스**는 [단일 흐름 양식](../examples/tec-pwl/workload-trace.xml)을 복사해 `File_Path`에 지정한다. 기본값은 나노초 단위 MQSim 입력이다. OP 존 이동을 켜면 시나리오당 흐름 하나와 데이터 캐시 끄기가 필요하다. 양식의 `Relay_Count=0`은 EOL까지 반복하므로 쓰기가 있는 트레이스를 사용하고, 입력 확인용 1회 실행에는 1을 쓴다.

## 로컬 재현

프로젝트 루트에서 다음 명령을 실행한다. 결과 폴더는 새 경로를 사용한다.

```powershell
python validation/validate_pwl_alpha.py --binary .\MQSim.exe --output .\runs\alpha-check
```

테스트는 별도 SSD 설정과 단일 흐름 트레이스를 생성한다. SSD 2개, P/E 한도 10, 40 ms 평가 주기로 쓰기 4,096건을 처리하고 `EAGER`와 `ON_DEMAND`의 결과를 `summary.csv`에 기록한다. 이 소형 입력의 첫 이동 시각은 최적 α를 결정하는 근거로 사용할 수 없다.

기본 설정을 유지하면서 한 번만 α를 바꾸려면 `-s`를 쓴다. 아래 명령은 위에서 만든 Lazy 테스트 입력을 별도 폴더에 복사해 원래 결과를 보존한다.

```powershell
$root = (Get-Location).Path
$trial = New-Item -ItemType Directory -Path .\runs\alpha-override
Copy-Item -Path .\runs\alpha-check\ON_DEMAND\default\ssd.xml, .\runs\alpha-check\ON_DEMAND\default\workload.xml, .\runs\alpha-check\ON_DEMAND\default\io.trace -Destination $trial.FullName
Push-Location $trial.FullName
try {
    & "$root\MQSim.exe" -i ssd.xml -w workload.xml -s "$root\examples\tec-pwl\alpha-025.xml"
} finally {
    Pop-Location
}
```

결과 XML의 `PWL_Alpha`는 실제 적용값이다. `Last_Evaluation_Wear_Threshold`는 마지막 정책 평가의 기준이고, 각 이동 기록의 `Wear_Threshold`는 해당 이동을 결정한 시점의 기준이다. 마모율과 임계값 모두 0~1 단위다. 이동이 없어도 적용한 α는 확인할 수 있다.
