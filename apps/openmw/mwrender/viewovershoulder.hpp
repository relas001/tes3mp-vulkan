#ifndef GAME_MWRENDER_VIEWOVERSHOULDER_H
#define GAME_MWRENDER_VIEWOVERSHOULDER_H

namespace MWRender
{
    class Camera;

    /// \brief Moves the third person camera above a shoulder of the player
    class ViewOverShoulderController
    {
    public:
        ViewOverShoulderController(Camera* camera);

        void update();

    private:
        void trySwitchShoulder();
        enum class Mode
        {
            RightShoulder,
            LeftShoulder,
            Combat,
            Swimming
        };

        Camera* mCamera;
        Mode mMode;
        bool mAutoSwitchShoulder;
        float mOverShoulderHorizontalOffset;
        float mOverShoulderVerticalOffset;
        bool mDefaultShoulderIsRight;
    };
}

#endif
