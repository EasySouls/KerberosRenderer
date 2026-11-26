using Kerberos.Core;

namespace Kerberos.Scene
{
    public static class Entities
    {
        public static Entity[] All()
        {
        
        }
    
        public static Entity[] With<T>() where T : Component, new ()
        {
        
        }

        public static Entity[] WithTag(string tag)
        {
        
        }

        public static Entity? Find(string name)
        {
        
        }

        public static Entity? FindFirst<T>() where T : Component, new()
        {
        
        }
    }
}