# 2-2 Algorithms (2023-2)

그래프 알고리즘 과제 - 최단경로/MST/연결성.

| 파일 | 알고리즘 |
|------|----------|
| `prim.java` | Prim 최소 신장 트리 (Java) |
| `dijkstra.java` | Dijkstra 최단 경로 (Java) |
| `prim_cpp.cpp` | Prim 알고리즘 (C++). 주석 처리된 Dijkstra 두 가지도 들어 있음 |
| `cutvertex.java`, `cutvertex.cpp` | Cut Vertex (단절점) 탐색 - DFS 기반 |

입력은 첫 줄에 정점 수와 간선 수, 이어서 간선마다 `a b w`(Cut Vertex는 `a b`)를 받는다.

```bash
g++ -std=c++17 prim_cpp.cpp -o prim && printf '4 5\n1 2 1\n1 3 4\n2 3 2\n2 4 7\n3 4 3\n' | ./prim
```

`prim.java`와 `dijkstra.java`는 작성 당시 그대로라, 컴파일은 되지만 실행하면 `IndexOutOfBoundsException`이 난다. `prim.java`는 우선순위 큐에 처음 넣을 때, `dijkstra.java`는 두 번째로 넣거나 처음 꺼낼 때 난다(1부터 세는 힙 인덱스와 `ArrayList` 인덱스가 맞지 않음). `prim.java`는 출력 가중치에 방문 표시값 1이 더해지는 문제도 있다.

나머지 파일은 실행되지만 아래 한계가 있다(2026-12-30에 돌려 확인).

- `prim_cpp.cpp`: 우선순위 큐가 1,000칸짜리 배열이라 간선이 많으면 넘친다. 정점 60개를 모두 이은 그래프(간선 1,770개)에서 죽었다.
- `cutvertex.cpp`, `cutvertex.java`: 1번 정점에서 닿는 곳만 본다. 그래프가 끊겨 있으면 다른 쪽의 단절점은 나오지 않는다. 정점 번호는 두 파일 모두 999까지만 쓸 수 있다.
