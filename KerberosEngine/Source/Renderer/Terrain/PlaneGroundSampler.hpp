#pragma once 

#include "GrassGroundSampler.hpp"

namespace Kerberos {

/**
 * Implementation of GrassGroundSampler that samples grass ground on a plane,
 * with constant height, normals pointing up.
 */
class PlaneGroundSampler : public GrassGroundSampler
{
public:
    explicit PlaneGroundSampler(const float planeY = 0.0f, const glm::vec3 planeNormal = glm::vec3(0.0f, 1.0f, 0.0f)) 
        : m_PlaneY(planeY), m_PlaneNormal(planeNormal) 
    {}

    GrassGroundSample Sample(const glm::vec2 worldXZ) const override
    {
        if (m_PlaneNormal == glm::vec3(0.0f, 1.0f, 0.0f))
        {
            return { .Height = m_PlaneY, .Normal = glm::vec3(0.0f, 1.0f, 0.0f), .IsValid = true };
        }
        else
        {
            const float d = -glm::dot(m_PlaneNormal, glm::vec3(0.0f, m_PlaneY, 0.0f));
            const float y = (-d - m_PlaneNormal.x * worldXZ.x - m_PlaneNormal.z * worldXZ.y) / m_PlaneNormal.y;
            return { .Height = y, .Normal = glm::normalize(m_PlaneNormal), .IsValid = true };
        }
    }
    
    std::string_view GetName() const override { return "Plane"; }
    
private:
    float m_PlaneY;
    glm::vec3 m_PlaneNormal;
};

}
