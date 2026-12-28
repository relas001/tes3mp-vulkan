#ifndef OPENMW_COMPONENTS_MISC_LOADONCE_H
#define OPENMW_COMPONENTS_MISC_LOADONCE_H

#include <condition_variable>
#include <mutex>
#include <set>
#include <string>

namespace Misc
{
    // Several threads may need the same file at the same time. The first one loads it, the others wait and find it in
    // the cache afterwards.
    class LoadOnce
    {
    public:
        class Lock
        {
        public:
            Lock(LoadOnce& files, const std::string& name)
                : mFiles(files)
            {
                std::unique_lock<std::mutex> lock(mFiles.mMutex);
                while (true)
                {
                    const auto [file, inserted] = mFiles.mLoading.insert(name);
                    if (inserted)
                    {
                        mFile = file;
                        return;
                    }
                    mFiles.mFinished.wait(lock);
                }
            }

            ~Lock()
            {
                {
                    const std::lock_guard<std::mutex> lock(mFiles.mMutex);
                    mFiles.mLoading.erase(mFile);
                }
                mFiles.mFinished.notify_all();
            }

            Lock(const Lock&) = delete;
            Lock& operator=(const Lock&) = delete;

        private:
            LoadOnce& mFiles;
            std::set<std::string>::iterator mFile;
        };

    private:
        std::mutex mMutex;
        std::condition_variable mFinished;
        std::set<std::string> mLoading;
    };
}

#endif
