// SPDX-License-Identifier: MIT
#include <FEXCore/Utils/WorkQueueThread.h>
#include <FEXCore/Utils/LogManager.h>

namespace FEXCore {

WorkQueueThread::WorkQueueThread(FEXCore::Threads::Flags ThreadFlags, const char* ThreadName) {
  Thread = FEXCore::Threads::Thread::Create(ThreadEntry, this, ThreadFlags, ThreadName);
}

WorkQueueThread::~WorkQueueThread() {
  if (Finished) {
    return;
  }

  {
    std::unique_lock lk {Mutex};
    Stop = true;
  }
  CV.notify_all();

  if (Thread && Thread->joinable()) {
    Thread->join(nullptr);
  }
}

void WorkQueueThread::Finish(std::chrono::milliseconds Limit) {
  Finished = true;

  std::unique_lock lk {Mutex};
  Stop = true;
  Deadline = std::chrono::steady_clock::now() + Limit;
  CV.notify_all();
  // The item that is running when the time is up still ends, so allow a bit more.
  CV.wait_for(lk, Limit + std::chrono::milliseconds(100), [this] { return Exited; });
}

void WorkQueueThread::QueueWork(fextl::unique_ptr<WorkItem> Work) {
  {
    std::unique_lock lk {Mutex};
    if (Stop) {
      return;
    }
    Queue.push_back(std::move(Work));
  }
  CV.notify_one();
}

void WorkQueueThread::ThreadProc() {
  while (true) {
    fextl::unique_ptr<WorkItem> Work;
    {
      std::unique_lock lk {Mutex};
      while (!(Stop || !Queue.empty())) {
        CV.wait(lk);
      }
      if (Queue.empty() || (Deadline && std::chrono::steady_clock::now() >= *Deadline)) {
        // nothing to do, or no time left for it? must be stopping
        LOGMAN_THROW_A_FMT(Stop, "WorkQueueThread wakes up empty but no Stop?");
        Exited = true;
        CV.notify_all();
        return;
      }

      Work = std::move(Queue.front());
      Queue.pop_front();
    }

    Work->Run();
    // Work is destroyed here
  }
}

} // namespace FEXCore
