using System;

namespace Kerberos.Scene
{
    /// <summary>
    /// Scene-wide entity queries. These are only valid while a scene is loaded and running.
    /// </summary>
    public static class Entities
    {
        /// <summary>
        /// Returns every entity in the active scene.
        /// </summary>
        public static Entity[] All()
        {
            return ToEntities(InternalCalls.Scene_GetAllEntities());
        }

        /// <summary>
        /// Returns every entity that has a component of type <typeparamref name="T"/>.
        /// </summary>
        public static Entity[] With<T>() where T : Component, new()
        {
            string typeName = typeof(T).FullName ?? typeof(T).Name;
            return ToEntities(InternalCalls.Scene_QueryEntities(typeName));
        }

        /// <summary>
        /// Returns every entity whose tag component matches <paramref name="tag"/>.
        /// </summary>
        public static Entity[] WithTag(string tag)
        {
            return ToEntities(InternalCalls.Scene_QueryEntitiesByTag(tag ?? string.Empty));
        }

        /// <summary>
        /// Finds the first entity with the given name, or <c>null</c> when none exists.
        /// </summary>
        public static Entity? Find(string name)
        {
            return string.IsNullOrEmpty(name) ? null : Entity.FindEntityByName(name);
        }

        /// <summary>
        /// Returns the first entity that has a component of type <typeparamref name="T"/>,
        /// or <c>null</c> when none exists.
        /// </summary>
        public static Entity? FindFirst<T>() where T : Component, new()
        {
            Entity[] matches = With<T>();
            return matches.Length > 0 ? matches[0] : null;
        }

        private static Entity[] ToEntities(ulong[] entityIDs)
        {
            Entity[] entities = new Entity[entityIDs.Length];
            for (int i = 0; i < entityIDs.Length; ++i)
                entities[i] = new Entity(entityIDs[i]);
            return entities;
        }
    }
}
