.PHONY: all clean test stress gui-test

all:
	./build.sh

clean:
	rm -f host_mq client_mq host_fifo client_fifo host_sock client_sock test_chat stress_chat test_protocol test_gui

test:
	CHAT_CONSOLE_ONLY=1 ./build.sh
	./test_protocol
	./test_chat

stress:
	CHAT_CONSOLE_ONLY=1 ./build.sh
	./stress_chat

gui-test:
	./build.sh
	QT_QPA_PLATFORM=offscreen ./test_gui
