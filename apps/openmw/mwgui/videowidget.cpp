#include "videowidget.hpp"

#include <cstring>

#include <extern/osg-ffmpeg-videoplayer/videoplayer.hpp>

#include <MyGUI_RenderManager.h>

#include <components/debug/debuglog.hpp>
#include <components/vfs/manager.hpp>

#include "../mwsound/movieaudiofactory.hpp"

namespace MWGui
{

VideoWidget::VideoWidget()
    : mVFS(nullptr)
{
    mPlayer.reset(new Video::VideoPlayer());
    setNeedKeyFocus(true);
}

VideoWidget::~VideoWidget()
{
    if (mTexture)
        MyGUI::RenderManager::getInstance().destroyTexture(mTexture);
}

void VideoWidget::setVFS(const VFS::Manager *vfs)
{
    mVFS = vfs;
}

void VideoWidget::playVideo(const std::string &video)
{
    mPlayer->setAudioFactory(new MWSound::MovieAudioFactory());

    Files::IStreamPtr videoStream;
    try
    {
        videoStream = mVFS->get(video);
    }
    catch (std::exception& e)
    {
        Log(Debug::Error) << "Failed to open video: " << e.what();
        return;
    }

    mPlayer->playVideo(videoStream, video);

    if (!mPlayer->getVideoData())
        return;

    if (mTexture && (mTexture->getWidth() != mPlayer->getVideoWidth()
                     || mTexture->getHeight() != mPlayer->getVideoHeight()))
    {
        MyGUI::RenderManager::getInstance().destroyTexture(mTexture);
        mTexture = nullptr;
    }

    if (!mTexture)
    {
        mTexture = MyGUI::RenderManager::getInstance().createTexture("video");
        mTexture->createManual(mPlayer->getVideoWidth(), mPlayer->getVideoHeight(),
                               MyGUI::TextureUsage::Dynamic, MyGUI::PixelFormat::R8G8B8A8);
    }

    setRenderItemTexture(mTexture);
    getSubWidgetMain()->_setUVSet(MyGUI::FloatRect(0.f, 0.f, 1.f, 1.f));
}

int VideoWidget::getVideoWidth()
{
    return mPlayer->getVideoWidth();
}

int VideoWidget::getVideoHeight()
{
    return mPlayer->getVideoHeight();
}

bool VideoWidget::update()
{
    bool playing = mPlayer->update();
    if (playing && mTexture)
    {
        if (void* data = mPlayer->getVideoData())
        {
            const size_t size = mTexture->getNumElemBytes() * mTexture->getWidth() * mTexture->getHeight();
            if (void* dst = mTexture->lock(MyGUI::TextureUsage::Write))
            {
                std::memcpy(dst, data, size);
                mTexture->unlock();
            }
        }
    }
    return playing;
}

void VideoWidget::stop()
{
    mPlayer->close();
}

void VideoWidget::pause()
{
    mPlayer->pause();
}

void VideoWidget::resume()
{
    mPlayer->play();
}

bool VideoWidget::isPaused() const
{
    return mPlayer->isPaused();
}

bool VideoWidget::hasAudioStream()
{
    return mPlayer->hasAudioStream();
}

void VideoWidget::autoResize(bool stretch)
{
    MyGUI::IntSize screenSize = MyGUI::RenderManager::getInstance().getViewSize();
    if (getParent())
        screenSize = getParent()->getSize();

    if (getVideoHeight() > 0 && !stretch)
    {
        double imageaspect = static_cast<double>(getVideoWidth())/getVideoHeight();

        int leftPadding = std::max(0, static_cast<int>(screenSize.width - screenSize.height * imageaspect) / 2);
        int topPadding = std::max(0, static_cast<int>(screenSize.height - screenSize.width / imageaspect) / 2);

        setCoord(leftPadding, topPadding,
                               screenSize.width - leftPadding*2, screenSize.height - topPadding*2);
    }
    else
        setCoord(0,0,screenSize.width,screenSize.height);
}

}
