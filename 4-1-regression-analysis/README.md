# 4-1 Regression Analysis - Term Project (2025-1)

축구 팀 시즌 기록을 사용한 회귀 분석 텀 프로젝트.

| 파일 | 내용 |
|------|------|
| `regression_termproject.R` | 변수 분포 확인, 단순회귀, 다중회귀 변수 선택, 모델 진단 코드 |

팀별 시즌 기록(`GD` 득실차, `Goals` 득점, `shots_pg` 경기당 슈팅, `Possession%` 점유율, `Pass%`, `AerialsWon` 공중볼 경합 승리)을 설명변수로 시즌 승점(`Pts`)을 예측한다. 다루는 내용은 다음과 같다.

- 변수별 히스토그램과 박스플롯, 설명변수별 단순회귀와 상관 히트맵
- 전체 변수 다중회귀에서 p-value가 큰 변수부터 하나씩 빼는 후진 제거, VIF로 다중공선성 확인
- 잔차 정규성(Q-Q plot, Shapiro-Wilk), 잔차 그림, 표준화 잔차·Cook's distance·leverage로 이상치와 영향점 확인
- `GD`를 뺀 모델과, `GD`·`Goals`의 제1주성분을 변수로 쓴 모델도 같은 방식으로 적합

```r
source("regression_termproject.R")
```

> 데이터셋 (`회귀분석.xlsx`)은 저장소에 포함되지 않음. 스크립트 첫머리의 `setwd("C:/R")`는 작성 당시 경로 그대로라, 실행하려면 데이터 위치에 맞게 바꿔야 한다. 다중회귀 부분에서 쓰는 `car` 패키지는 첫머리 설치 목록에 없어 따로 설치해야 한다.
