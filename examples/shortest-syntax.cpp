/start "Welcome"
/help "Use /start to begin." HTML mute
text "You wrote: {text}"
callback_query "Received" alert
inline_query []
/photo "Photo" https://example.com/photo.jpg
/location 16.8409 96.1735
/poll "Tea?" [Yes, No]
/send "Choose" [Yes:yes, No:no] mute
/album [photo:https://example.com/a.jpg, video:BAACAg]
/welcome "Welcome {text}" | photo:https://example.com/a.jpg "A photo"
/updates
