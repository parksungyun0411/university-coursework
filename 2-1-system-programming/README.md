# 2-1 System Programming (2023-1)

리눅스/Unix 시스템 프로그래밍 - 프로세스/파이프/파일 I/O.

| 파일 | 내용 |
|------|------|
| `hw2_pipe_processes.c` | HW2: 자식 프로세스 N개를 fork해 파일을 나눠 읽고 영문자 수를 세기. 파일 이름과 달리 pipe는 쓰지 않음 |
| `hw3_pipe_file_read.c` | HW3: HW2에 pipe를 더해 자식이 센 값을 부모가 합산. 합계 변수 `totalletter`를 초기화하지 않아 합계가 틀리게 나올 수 있음 |

```bash
gcc hw2_pipe_processes.c -o hw2 && ./hw2 input.txt 4   # 읽을 파일, 프로세스 수
```
