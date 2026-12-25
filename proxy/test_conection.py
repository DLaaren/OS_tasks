import socket

try:
    with socket.create_connection(("127.0.0.1", 1234), timeout=3):
        print("Подключение успешно")
except OSError as error:
    print(f"Ошибка подключения: {error}")
    raise SystemExit(1)