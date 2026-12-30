# 1-2 Java Programming (2020-2)

Java 객체지향 기본 과제.

| 파일 | 내용 |
|------|------|
| `hw2.java` | 과제 2 |
| `hw3.java` | 과제 3 |
| `quiz_ProgrammingLang.java` | 퀴즈: 추상 클래스 `ProgrammingLang`과 하위 클래스 3개. 2026-05-24에 새로 작성한 파일이며, 시험 때 쓴 원본(미완성, 컴파일 안 됨)은 커밋 `42570c0`에 있다 |
| `final_exam.java` | 기말 과제: import와 빈 클래스 선언만 있는 미완성 파일 |

```bash
javac hw2.java && java hw2
```

## 남아 있는 문제

과제 코드는 고치지 않았다. 2026-12-30에 JDK 17로 돌려 보고 찾은 것이다.

- `hw2.java`: 숫자 개수를 0으로 넣거나 숫자에 음수가 있으면 `ArrayIndexOutOfBoundsException`이 난다.
- `hw3.java`: 입력을 끝내는 0까지 목록에 저장한다. 그래서 0을 찾으면 1개 찾았다고 나오고, 마지막 숫자가 출력에서 빠진다.
