
```bash
sudo apt update
sudo apt install -y build-essential cmake make qt6-base-dev
```

## Build

```bash
cd lab2
make
```

without Qt:

```bash
CHAT_CONSOLE_ONLY=1 ./build.sh
```

## Run the GUI

In terminal 1:

```bash
./host_mq
```

The host window displays its PID. In terminal 2, replace `12345` with that PID:

```bash
./client_mq 12345
```

## Console mode

The Qt build supports `--console` as an alternative user interface:

```bash
./host_sock --console
./client_sock 12345 --console
```

Commands:

| Command | Action |
| --- | --- |
| `g Hello` | Global message |
| `p Hello` | Private message to the other endpoint |
| `ph Hello` | Private message addressed to Host |
| `pc Hello` | Private message addressed to Client |
| `ag Hello` | Queue global message asynchronously |
| `aph Hello` | Queue private message to Host asynchronously |
| `apc Hello` | Queue private message to Client asynchronously |
| `f` | Host forwards its latest client message globally |
| `fp` | Host forwards its latest client message privately |
| `q` | Exit |

## tests

```bash
make test
make stress
```

On a Linux desktop with Qt installed, UI tests can also run without a visible display:

```bash
make gui-test
```