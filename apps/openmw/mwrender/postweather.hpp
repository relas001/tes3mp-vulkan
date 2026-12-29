#ifndef OPENMW_MWRENDER_POSTWEATHER_H
#define OPENMW_MWRENDER_POSTWEATHER_H

namespace MWRender
{
    // Weather for the effects (omw.weatherID, omw.sunVis and others). It has its own header without VSG, because
    // the weather manager includes it. Written and read in the main thread.
    struct PostWeather
    {
        int current = 0;
        int next = -1;
        float transition = 0.f; // WeatherManager::mTransitionFactor
        bool night = false; // the sun is below the horizon, WeatherResult::mNight starts an hour before that
        float sunVisibility = 1.f;
    };

    void setPostProcessWeather(const PostWeather& weather);

    // omw.sunVis of the current frame, 0 when there is no direct sun
    float postProcessSunVisibility();
}

#endif
