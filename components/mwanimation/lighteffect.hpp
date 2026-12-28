#ifndef VSGOPENMW_MWANIMATION_LIGHTEFFECT_H
#define VSGOPENMW_MWANIMATION_LIGHTEFFECT_H

namespace MWAnim
{
    class Object;

    /*
     * The light of the magic effect Light, 0 removes it.
     */
    void setLightEffect(MWAnim::Object& obj, float magnitude);
}

#endif
