# 2-1 Data Structures (2023-1, 자료구조 및 알고리즘)

C 언어로 직접 구현한 기본 자료구조.

| 파일 | 내용 |
|------|------|
| `linklist1.c`, `linklist2.c`, `linklist3.c` | 단순 연결 리스트 구현 (5주차) |
| `queue.c`, `queue진짜.c` | 배열 기반 큐 (6주차). `queue진짜.c`는 메뉴로 enqueue·dequeue를 고르는 버전 |
| `stack.c` | 스택 (6주차) |

```bash
gcc linklist1.c -o ll1 && ./ll1
```

## 남아 있는 문제

과제 코드는 고치지 않았다. 2026-12-30에 macOS에서 돌려 보고 찾은 것이다.

- `stack.c`: 수식을 100바이트 배열에 받으므로 100자부터 배열을 넘쳐 프로그램이 죽는다. 빈칸이 있으면 그 앞까지만 읽는다.
- `queue진짜.c`: 꺼낸 자리를 다시 쓰지 않는다. 지금까지 넣은 횟수가 100번이면 큐가 비어 있어도 다음 enqueue에서 "Queue is full"을 출력하고 끝난다.
