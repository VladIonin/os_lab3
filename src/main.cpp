#define _CRT_SECURE_NO_WARNINGS

#include <iostream>
#include <string>
#include <ctime>
#include <sstream>
#include <vector>
#include <iomanip>

#include "my_shmem.hpp"
#include "my_thread.hpp"

using namespace cplib;

#if defined(WIN32) || defined(_WIN32)
    #include <windows.h>
    #include <process.h>
    #define GETPID _getpid
    typedef HANDLE ProcessHandle;
    const ProcessHandle INVALID_PROC_HANDLE = NULL;
    const std::string EXE_EXTENSION = ".exe";
#else
    #include <unistd.h>
    #include <sys/types.h>
    #include <sys/wait.h>
    #include <sys/time.h>
    #define GETPID getpid
    typedef pid_t ProcessHandle;
    const ProcessHandle INVALID_PROC_HANDLE = -1;
    const std::string EXE_EXTENSION = "";
#endif

// Структура данных общей памяти
struct SharedData {
    int counter;
    int master_pid; // PID процесса, ответственного за логирование/запуск
};

const char* SHM_NAME = "lab3_shared_memory";
const char* LOG_FILE = "lab3_log.txt";

// Получить текущую временную метку как строку
std::string GetTimeStamp() {
    char buffer[64];
    time_t now = time(NULL);
    struct tm* tm_info = localtime(&now);
    
    int millis = 0;
#if defined(WIN32) || defined(_WIN32)
    SYSTEMTIME st;
    GetSystemTime(&st);
    millis = st.wMilliseconds;
#else
    struct timeval tv;
    gettimeofday(&tv, NULL);
    millis = tv.tv_usec / 1000;
#endif

    strftime(buffer, 64, "%Y-%m-%d %H:%M:%S", tm_info);
    std::stringstream ss;
    ss << buffer << "." << std::setfill('0') << std::setw(3) << millis;
    return ss.str();
}

// Потокобезопасное логирование в файл
void WriteLog(const std::string& msg) {
    // Открывать и закрывать файл каждый раз, чтобы обеспечить сброс и обмен
    FILE* f = fopen(LOG_FILE, "a");
    if (f) {
        fprintf(f, "%s\n", msg.c_str());
        fclose(f);
    }
}

std::string GetSelfPath(const char* argv0) {
    return std::string(argv0);
}

// Поток 1: Увеличивает счётчик каждые 300мс
class CounterThread : public cplib::Thread {
    cplib::SharedMem<SharedData>* _shm;
public:
    CounterThread(cplib::SharedMem<SharedData>* shm) : _shm(shm) {}

protected:
    void Main() override {
        while (true) {
            // Проверить сигнал остановки с прерыванием
            Event e = Wait(0.3); 
            if (e.Type() == THREAD_STOP_SIG) break;

            if (_shm->IsValid()) {
                _shm->Lock();
                _shm->Data()->counter++;
                _shm->Unlock();
            }
        }
    }
};

// Поток 2: Обрабатывает логирование (1с) и запуск процессов (3с)
class MasterThread : public cplib::Thread {
    cplib::SharedMem<SharedData>* _shm;
    std::string _exePath;
    ProcessHandle _child1;
    ProcessHandle _child2;
    int _spawnTimer;

public:
    MasterThread(cplib::SharedMem<SharedData>* shm, const char* exePath) 
        : _shm(shm), _exePath(exePath), _child1(INVALID_PROC_HANDLE), _child2(INVALID_PROC_HANDLE), _spawnTimer(0) {}

    ~MasterThread() {
        // Очистить дескрипторы, если необходимо
#if defined(WIN32) || defined(_WIN32)
        if (_child1 != INVALID_PROC_HANDLE) CloseHandle(_child1);
        if (_child2 != INVALID_PROC_HANDLE) CloseHandle(_child2);
#endif
    }

protected:
    void Main() override {
        while (true) {
            Event e = Wait(1.0); // Ждать 1 секунду
            if (e.Type() == THREAD_STOP_SIG) break;

            if (!_shm->IsValid()) continue;

            int myPid = GETPID();
            bool isMaster = false;

            // Выборы мастер-процесса / проверка
            _shm->Lock();
            if (_shm->Data()->master_pid == 0) {
                _shm->Data()->master_pid = myPid; // Претендовать на мастера
            }
            if (_shm->Data()->master_pid == myPid) {
                isMaster = true;
            }
            int currentCounter = _shm->Data()->counter;
            _shm->Unlock();

            if (!isMaster) continue; // Не мастер-процесс, ничего не делаем

            // Логировать текущий статус (каждые 1с)
            std::stringstream ss;
            ss << GetTimeStamp() << " | PID: " << myPid << " | Counter: " << currentCounter;
            WriteLog(ss.str());

            // Запустить копии (каждые 3с)
            _spawnTimer++;
            if (_spawnTimer >= 3) {
                _spawnTimer = 0;
                SpawnCopy(1, _child1);
                SpawnCopy(2, _child2);
            }
        }
    }

    void SpawnCopy(int type, ProcessHandle& handle) {
        // Проверить, все ещё ли запущен предыдущий процесс
        bool isRunning = false;
        
#if defined(WIN32) || defined(_WIN32)
        if (handle != INVALID_PROC_HANDLE) {
            DWORD exitCode;
            if (GetExitCodeProcess(handle, &exitCode) && exitCode == STILL_ACTIVE) {
                isRunning = true;
            } else {
                CloseHandle(handle);
                handle = INVALID_PROC_HANDLE;
            }
        }
#else
        if (handle != INVALID_PROC_HANDLE) {
            int status;
            pid_t result = waitpid(handle, &status, WNOHANG);
            if (result == 0) {
                isRunning = true;
            } else {
                handle = INVALID_PROC_HANDLE;
            }
        }
#endif

        if (isRunning) {
            std::stringstream ss;
            ss << GetTimeStamp() << " | PID: " << GETPID() << " | Copy " << type << " is still running. Skip.";
            WriteLog(ss.str());
            return;
        }

        // Подготовить командную строку
        std::string cmd = "\"" + _exePath + "\" " + (type == 1 ? "1" : "2");

        // Запустить
#if defined(WIN32) || defined(_WIN32)
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        ZeroMemory(&si, sizeof(si));
        si.cb = sizeof(si);
        ZeroMemory(&pi, sizeof(pi));

        std::vector<char> cmdVec(cmd.begin(), cmd.end());
        cmdVec.push_back(0);

        if (CreateProcessA(NULL, &cmdVec[0], NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
            handle = pi.hProcess;
            CloseHandle(pi.hThread);
        }
#else
        pid_t pid = fork();
        if (pid == 0) {
            execl(_exePath.c_str(), _exePath.c_str(), (type == 1 ? "1" : "2"), (char*)NULL);
            exit(1);
        } else if (pid > 0) {
            handle = pid;
        }
#endif
    }
};

void RunCopy1(cplib::SharedMem<SharedData>& shm) {
    int pid = GETPID();
    std::stringstream ss;
    
    // Логировать старт
    ss << GetTimeStamp() << " | PID: " << pid << " | Copy 1 Started";
    WriteLog(ss.str());

    // Задача копии 1
    shm.Lock();
    shm.Data()->counter += 10;
    shm.Unlock();

    // Логировать выход
    ss.str("");
    ss << GetTimeStamp() << " | PID: " << pid << " | Copy 1 Exit";
    WriteLog(ss.str());
}

void RunCopy2(cplib::SharedMem<SharedData>& shm) {
    int pid = GETPID();
    std::stringstream ss;

    // Логировать старт
    ss << GetTimeStamp() << " | PID: " << pid << " | Copy 2 Started";
    WriteLog(ss.str());

    // Задача копии 2
    shm.Lock();
    shm.Data()->counter *= 2;
    shm.Unlock();

    cplib::Thread::Sleep(2.0);

    shm.Lock();
    shm.Data()->counter /= 2;
    shm.Unlock();

    // Логировать выход
    ss.str("");
    ss << GetTimeStamp() << " | PID: " << pid << " | Copy 2 Exit";
    WriteLog(ss.str());
}

int main(int argc, char* argv[]) {

    // Опредляем режим на основе аргументов
    int mode = 0;
    if (argc > 1) {
        mode = atoi(argv[1]);
    }

    // Инициализировать общую память
    cplib::SharedMem<SharedData> shm(SHM_NAME);
    
    if (!shm.IsValid()) {
        std::cerr << "Failed to open shared memory!" << std::endl;
        return 1;
    }

    if (mode == 1) {
        RunCopy1(shm);
        return 0;
    } 
    else if (mode == 2) {
        RunCopy2(shm);
        return 0;
    }

    int myPid = GETPID();

    // Логировать старт
    {
        std::stringstream ss;
        ss << GetTimeStamp() << " | PID: " << myPid << " | Main Program Started";
        WriteLog(ss.str());
    }

    // Запустить потоки
    CounterThread counterThread(&shm);
    MasterThread masterThread(&shm, argv[0]);

    counterThread.Start();
    masterThread.Start();

    // Цикл интерфейса
    std::cout << "Program running (PID: " << myPid << ")." << std::endl;
    std::cout << "Type a number to set counter, or 'q' to quit." << std::endl;

    std::string input;
    while (std::cin >> input) {
        if (input == "q" || input == "Q") break;
        
        try {
            int newVal = std::stoi(input);
            shm.Lock();
            shm.Data()->counter = newVal;
            shm.Unlock();
            std::cout << "Counter set to " << newVal << std::endl;
        } catch (...) {
            std::cout << "Invalid input." << std::endl;
        }
    }

    // Очистка
    counterThread.Stop();
    masterThread.Stop();

    // Отпустить местер-процесс, если мы его держали
    shm.Lock();
    if (shm.Data()->master_pid == myPid) {
        shm.Data()->master_pid = 0;
    }
    shm.Unlock();

    return 0;
}