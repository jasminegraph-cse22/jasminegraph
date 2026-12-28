"""Ask JasmineGraph several graphrag questions at the same time and report the answers and times.

Examples:
    python3 parallel_questions.py --graph 2
    python3 parallel_questions.py --graph 2 --count 4
    python3 parallel_questions.py --graph 2 --questions my_questions.txt    (one question per line)
"""
import argparse
import socket
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor

QUESTIONS = [
    'When was Radio City started?',
    'Which cities does Radio City broadcast from?',
    'What languages does Radio City play songs in?',
    'What frequency does Radio City broadcast on?',
    'Which country is Radio City in?',
    'What type of organization is Radio City?',
    'Does Radio City broadcast from Mumbai?',
    'Does Radio City play English songs?',
    'Is Radio City available in New Delhi?',
    'What kind of songs does Radio City play?',
]

print_lock = threading.Lock()


def log(message):
    """Print without mixing the lines of different threads."""
    with print_lock:
        print(message, flush=True)


def read_until(sock, text):
    """Read from the master until it sends the text. An error message ends in a closed connection or a timeout."""
    data = b''
    while text.encode() not in data:
        try:
            chunk = sock.recv(4096)
        except socket.timeout:
            chunk = b''
        if not chunk:
            reply = data.decode(errors='replace').strip()
            raise RuntimeError(f'expected "{text}" but got "{reply}"')
        data += chunk


def read_answer(sock):
    """Read the answer, which ends with a line that says done."""
    data = b''
    while not (data == b'done\r\n' or data.endswith(b'\ndone\r\n')):
        chunk = sock.recv(4096)
        if not chunk:
            raise RuntimeError('connection closed early: ' + data.decode(errors='replace').strip())
        data += chunk
    return data[:-len(b'done\r\n')].decode(errors='replace').strip()


def ask(number, question, args):
    """Ask one question on its own connection. Returns (number, question, answer, error, start, end)."""
    time.sleep((number - 1) * args.delay)
    start = time.time()
    log(f'[{number}] asked: {question}')
    answer, error = '', ''
    try:
        with socket.create_connection((args.host, args.port), timeout=30) as sock:
            sock.sendall(b'graphrag\n')
            for prompt, reply in (
                    ('Graph ID:', args.graph),
                    ('Input natural language query:', question),
                    ('LLM runner hostname:port:', args.llm),
                    ('LLM inference engine? ollama/vllm?', args.engine),
                    ('What is the LLM you want to use?:', args.model)):
                read_until(sock, prompt + '\r\n')
                sock.sendall(reply.encode() + b'\n')
            sock.settimeout(args.timeout)
            answer = read_answer(sock)
            sock.sendall(b'exit\n')
        if not answer:
            error = 'empty answer'
    except socket.timeout:
        error = f'no answer after {args.timeout} s'
    except (OSError, RuntimeError) as exc:
        error = str(exc)
    end = time.time()
    log(f'[{number}] {"FAILED: " + error if error else "answered"} after {end - start:.0f} s')
    return number, question, answer, error, start, end


def main():
    """Run the questions and print a summary. The exit code is 1 if any question failed."""
    parser = argparse.ArgumentParser(description='Ask several graphrag questions at the same time.')
    parser.add_argument('--graph', required=True, help='graph ID')
    parser.add_argument('--questions', help='text file with one question per line')
    parser.add_argument('--count', type=int, default=10, help='number of questions (default 10)')
    parser.add_argument('--delay', type=float, default=0.5,
                        help='seconds between the starts of two questions (default 0.5, 0 = same instant)')
    parser.add_argument('--host', default='localhost')
    parser.add_argument('--port', type=int, default=7777)
    parser.add_argument('--llm', default='http://ollama:11434', help='LLM address as the workers see it')
    parser.add_argument('--engine', default='ollama', choices=['ollama', 'vllm'])
    parser.add_argument('--model', default='gemma3:4b')
    parser.add_argument('--timeout', type=int, default=1800, help='seconds to wait for an answer (default 1800)')
    args = parser.parse_args()

    questions = QUESTIONS
    if args.questions:
        with open(args.questions, encoding='utf-8') as file:
            questions = [line.strip() for line in file if line.strip()]
    if not questions or args.count < 1:
        parser.error('there are no questions to ask')
    # Repeat the list if more questions are wanted than it has
    questions = [questions[i % len(questions)] for i in range(args.count)]

    with ThreadPoolExecutor(len(questions)) as pool:
        results = list(pool.map(lambda item: ask(item[0], item[1], args), enumerate(questions, 1)))

    print('\n===== Answers =====')
    for number, question, answer, error, start, end in results:
        print(f'\n[{number}] {question}  ({end - start:.0f} s)')
        print('FAILED: ' + error if error else answer)

    times = [end - start for *_, start, end in results]
    failed = sum(1 for result in results if result[3])
    total = max(result[5] for result in results) - min(result[4] for result in results)
    print('\n===== Summary =====')
    print(f'Answered: {len(results) - failed} of {len(results)}')
    print(f'Total time: {total:.0f} s')
    print(f'Per question: fastest {min(times):.0f} s, average {sum(times) / len(times):.0f} s, '
          f'slowest {max(times):.0f} s')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
